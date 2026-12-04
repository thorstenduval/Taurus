// MMU tests: page-table walks, permissions, domains, alignment, FCSE, TLB maintenance.
#include "harness.h"

namespace {

constexpr u32 TT = 0x100000;       // first-level table (16 KB aligned)
constexpr u32 L2 = 0x108000;       // coarse second-level tables (1 KB each), fine tables (4 KB)
constexpr u32 HI = 0x10000000;     // extra RAM used as remap target (16 MB)

struct M : Sys {
  M() {
    bus.map_ram(HI, 0x1000000, "hi");
    for (u32 i = 0; i < 4096; ++i) bus.write32(TT + i * 4, 0);
    for (u32 i = 0; i < 0x1000; i += 4) bus.write32(L2 + i, 0);
    section(0, 0, 3);
    section(1, 1, 3);
    for (u32 off = 0; off < 0x20; off += 4) bus.write32(off, 0xEAFFFFFE /* b .-0 */);
  }
  void l1(u32 mb, u32 desc) { bus.write32(TT + mb * 4, desc); }
  void section(u32 mb, u32 pa_mb, u32 ap, u32 dom = 0) { l1(mb, (pa_mb << 20) | (ap << 10) | (dom << 5) | 0x12); }
  void coarse(u32 mb, u32 l2, u32 dom = 0) { l1(mb, l2 | (dom << 5) | 1); }
  void fine(u32 mb, u32 l2, u32 dom = 0) { l1(mb, l2 | (dom << 5) | 3); }
  void enable(u32 dacr = 0x1) {  // domain 0 client by default
    cpu.cp15_write(0, 2, 0, 0, TT);
    cpu.cp15_write(0, 3, 0, 0, dacr);
    cpu.cp15_write(0, 1, 0, 0, cpu.c1() | 1);
  }
  void set_c1(u32 bits, bool on) {
    cpu.cp15_write(0, 1, 0, 0, on ? (cpu.c1() | bits) : (cpu.c1() & ~bits));
  }
  // Runs one instruction at CODE with r0 = va.
  void one(u32 insn, u32 va, u32 r1 = 0) {
    bus.write32(CODE, insn);
    cpu.set_reg(0, va);
    cpu.set_reg(1, r1);
    cpu.set_pc(CODE);
    cpu.run(1);
  }
  bool aborted() const { return cpu.pc() == 0x10 && (cpu.cpsr() & 0x1F) == MODE_ABT; }
};

const u32 LDR = 0xE5901000 /* ldr r1, [r0] */;
const u32 STR = 0xE5801000 /* str r1, [r0] */;

}  // namespace

TEST(mmu_section_remap_and_fetch) {
  M s;
  s.section(5, 0x100, 3);  // VA 0x00500000 -> PA 0x10000000 (HI)
  s.bus.write32(HI + 0x10, 0xCAFE0001);
  s.enable();
  CHECK(s.cpu.mmu_enabled());
  s.one(LDR, 0x00500010);
  CHECK_EQ(s.r(1), 0xCAFE0001);
  s.one(STR, 0x00500020, 0x1234);
  CHECK_EQ(s.bus.read32(HI + 0x20), 0x1234);
  // Execute code through the remapped section.
  s.bus.write32(HI + 0x100, 0xE3A0504D /* mov r5, #77 */);
  s.bus.write32(HI + 0x104, 0xEAFFFFFE /* b .-0 */);
  s.cpu.set_pc(0x00500100);
  s.cpu.run(2);
  CHECK_EQ(s.r(5), 77); CHECK_EQ(s.cpu.pc(), 0x00500104);
  // translate() agrees.
  u32 pa = 0;
  CHECK(s.cpu.translate(0x00512345, pa, Access::Read, false)); CHECK_EQ(pa, HI + 0x12345);
  CHECK(s.cpu.translate(0x00001000, pa, Access::Fetch, true)); CHECK_EQ(pa, 0x1000);
  CHECK(!s.cpu.translate(0x00900000, pa, Access::Read, false));
}

TEST(mmu_enable_with_cp15_instructions) {
  M s;
  s.section(4, 0x100, 3);
  s.bus.write32(HI + 0x40, 0xBEEF);
  s.cpu.set_reg(0, TT);
  s.cpu.set_reg(1, 0x1);        // domain 0 client
  s.cpu.set_reg(2, 0x00500040 - 0x100000);  // VA in section 4: 0x00400040
  s.arm({
      0xEE020F10 /* mcr p15, 0, r0, c2, c0, 0 */,
      0xEE031F10 /* mcr p15, 0, r1, c3, c0, 0 */,
      0xEE113F10 /* mrc p15, 0, r3, c1, c0, 0 */,
      0xE3833001 /* orr r3, r3, #1 */,
      0xEE013F10 /* mcr p15, 0, r3, c1, c0, 0 */,
      0xE5924000 /* ldr r4, [r2] */,
      0xE3C33001 /* bic r3, r3, #1 */,
      0xEE013F10 /* mcr p15, 0, r3, c1, c0, 0 */,
  }, 6);
  CHECK(s.cpu.mmu_enabled());
  CHECK_EQ(s.r(4), 0xBEEF);
  s.cpu.run(2);
  CHECK(!s.cpu.mmu_enabled());
  s.cpu.set_reg(2, 0x00400040);
  s.one(LDR, 0x00400040);  // MMU off again: identity (RAM at 0 is zero there)
  CHECK_EQ(s.r(1), 0);
}

TEST(mmu_coarse_small_and_large_pages) {
  M s;
  s.coarse(6, L2);
  // Small page: VA 0x00601000 -> PA HI+0x5000, AP=3 for all subpages.
  s.bus.write32(L2 + 1 * 4, (HI + 0x5000) | 0xFF0 | 2);
  // Large page: VA 0x00610000.. -> PA HI+0x20000 (16 replicated entries starting at index 0x10).
  for (u32 i = 0; i < 16; ++i) s.bus.write32(L2 + (0x10 + i) * 4, (HI + 0x20000) | 0xFF0 | 1);
  s.bus.write32(HI + 0x5ABC, 0x11112222);
  s.bus.write32(HI + 0x24320, 0x33334444);
  s.enable();
  s.one(LDR, 0x00601ABC);
  CHECK_EQ(s.r(1), 0x11112222);
  s.one(LDR, 0x00614320);
  CHECK_EQ(s.r(1), 0x33334444);
  s.one(STR, 0x0061FFFC, 0x55);
  CHECK_EQ(s.bus.read32(HI + 0x2FFFC), 0x55);
  // Unmapped page in a mapped table: page translation fault (0x7), domain 0, FAR = address.
  s.one(LDR, 0x00602000);
  CHECK(s.aborted());
  CHECK_EQ(s.cpu.dfsr(), 0x7); CHECK_EQ(s.cpu.far(), 0x00602000);
  CHECK_EQ(s.r(14), CODE + 8);
  // Unmapped first-level entry: section translation fault (0x5).
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.one(LDR, 0x00A00000);
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr(), 0x5);
}

TEST(mmu_fine_table_tiny_pages) {
  M s;
  s.fine(7, L2);  // fine tables are 4 KB aligned; L2 is
  // Tiny pages: 1 KB. VA 0x00700400 (index 1) -> PA HI+0x800, AP=3; VA 0x00700800 (index 2) -> HI+0x4400.
  s.bus.write32(L2 + 1 * 4, (HI + 0x800) | (3 << 4) | 3);
  s.bus.write32(L2 + 2 * 4, (HI + 0x4400) | (3 << 4) | 3);
  s.bus.write32(HI + 0x8F0, 0xAAAA0001);
  s.bus.write32(HI + 0x44F0, 0xBBBB0002);
  s.enable();
  s.one(LDR, 0x007004F0);
  CHECK_EQ(s.r(1), 0xAAAA0001);
  s.one(LDR, 0x007008F0);
  CHECK_EQ(s.r(1), 0xBBBB0002);
  s.one(LDR, 0x00700000);  // index 0: fault
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr(), 0x7);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  u32 pa;
  CHECK(s.cpu.translate(0x007004F0, pa, Access::Read, false)); CHECK_EQ(pa, HI + 0x8F0);
  CHECK(s.cpu.translate(0x007008F0, pa, Access::Read, false)); CHECK_EQ(pa, HI + 0x44F0);
}

TEST(mmu_subpage_permissions) {
  M s;
  s.coarse(6, L2);
  // One 4 KB small page, subpages 0..3 have AP = 3, 2, 1, 0 (bits 11:10 is subpage 3).
  u32 aps = (3u << 4) | (2u << 6) | (1u << 8) | (0u << 10);
  s.bus.write32(L2 + 0, (HI + 0x1000) | aps | 2);
  s.enable();
  u32 pa;
  const struct { u32 va; bool priv_w, user_r, user_w, priv_r; } t[4] = {
      {0x00600000, true, true, true, true},     // AP 3
      {0x00600400, true, true, false, true},    // AP 2: user read only
      {0x00600800, true, false, false, true},   // AP 1: privileged only
      {0x00600C00, false, false, false, false}, // AP 0 with S=R=0: no access
  };
  for (const auto& e : t) {
    CHECK_EQ(s.cpu.translate(e.va, pa, Access::Read, false), e.priv_r);
    CHECK_EQ(s.cpu.translate(e.va, pa, Access::Write, false), e.priv_w);
    CHECK_EQ(s.cpu.translate(e.va, pa, Access::Read, true), e.user_r);
    CHECK_EQ(s.cpu.translate(e.va, pa, Access::Write, true), e.user_w);
  }
  // The physical address uses the whole page.
  CHECK(s.cpu.translate(0x00600F00, pa, Access::Read, false) == false);
  CHECK(s.cpu.translate(0x006008FC, pa, Access::Read, false)); CHECK_EQ(pa, HI + 0x1000 + 0x8FC);
  // Executing accesses hits the right subpage permissions (user mode write to subpage 1).
  s.cpu.set_cpsr(MODE_USR);
  s.one(STR, 0x00600400, 1);
  CHECK(s.aborted());
  CHECK_EQ(s.cpu.dfsr(), 0xF);  // page permission fault, domain 0
  CHECK_EQ(s.cpu.far(), 0x00600400);
}

TEST(mmu_ap_with_s_and_r_bits) {
  M s;
  s.section(8, 0x100, 0);  // AP = 0: access controlled by S and R
  s.enable();
  u32 pa;
  CHECK(!s.cpu.translate(0x00800000, pa, Access::Read, false));  // S=0 R=0
  s.set_c1(1u << 8, true);   // S: privileged read only
  CHECK(s.cpu.translate(0x00800000, pa, Access::Read, false));
  CHECK(!s.cpu.translate(0x00800000, pa, Access::Write, false));
  CHECK(!s.cpu.translate(0x00800000, pa, Access::Read, true));
  s.set_c1(1u << 8, false);
  s.set_c1(1u << 9, true);   // R: read only for everyone
  CHECK(s.cpu.translate(0x00800000, pa, Access::Read, false));
  CHECK(s.cpu.translate(0x00800000, pa, Access::Read, true));
  CHECK(!s.cpu.translate(0x00800000, pa, Access::Write, false));
  CHECK(!s.cpu.translate(0x00800000, pa, Access::Write, true));
  s.set_c1(1u << 8, true);   // S and R both set: reserved, no access
  CHECK(!s.cpu.translate(0x00800000, pa, Access::Read, false));
  // Store faults with a section permission fault (0xD) and the domain in FSR[7:4].
  s.set_c1(1u << 8, false);
  s.section(9, 0x101, 0, 5);
  s.cpu.cp15_write(0, 3, 0, 0, 0x1 | (1u << 10));  // domain 5 client
  s.one(STR, 0x00900000, 1);
  CHECK(s.aborted());
  CHECK_EQ(s.cpu.dfsr(), 0x5D); CHECK_EQ(s.cpu.far(), 0x00900000);
}

TEST(mmu_standard_ap_values) {
  M s;
  s.section(8, 0x100, 1);   // priv RW only
  s.section(9, 0x101, 2);   // priv RW, user RO
  s.section(10, 0x102, 3);  // all RW
  s.enable();
  u32 pa;
  const bool exp[3][4] = {{true, true, false, false}, {true, true, true, false}, {true, true, true, true}};
  for (u32 i = 0; i < 3; ++i) {
    u32 va = (8 + i) << 20;
    CHECK_EQ(s.cpu.translate(va, pa, Access::Read, false), exp[i][0]);
    CHECK_EQ(s.cpu.translate(va, pa, Access::Write, false), exp[i][1]);
    CHECK_EQ(s.cpu.translate(va, pa, Access::Read, true), exp[i][2]);
    CHECK_EQ(s.cpu.translate(va, pa, Access::Write, true), exp[i][3]);
    CHECK_EQ(s.cpu.translate(va, pa, Access::Fetch, true), exp[i][2]);
  }
}

TEST(mmu_domains) {
  M s;
  s.section(8, 0x100, 0, 2);   // AP=0 (no access via S/R=0) in domain 2
  s.section(9, 0x101, 3, 3);
  s.section(10, 0x102, 3, 4);
  s.coarse(11, L2, 6);
  s.bus.write32(L2, (HI + 0x3000) | 0xFF0 | 2);
  // Domain 2: manager (ignores AP); domain 3: no access; domain 4: reserved (acts as no access);
  // domain 6 (page table): no access.
  s.enable(0x1 | (3u << 4) | (0u << 6) | (2u << 8) | (0u << 12));
  u32 pa;
  CHECK(s.cpu.translate(0x00800000, pa, Access::Write, true));  // manager: AP=0 ignored
  CHECK(!s.cpu.translate(0x00900000, pa, Access::Read, false));
  CHECK(!s.cpu.translate(0x00A00000, pa, Access::Read, false));
  CHECK(!s.cpu.translate(0x00B00000, pa, Access::Read, false));
  s.one(LDR, 0x00900000);
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr(), 0x39);  // section domain fault 0x9, domain 3
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.one(LDR, 0x00B00000);
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr(), 0x6B);  // page-table domain fault 0xB, domain 6
  // Changing DACR takes effect immediately (TLB flushed).
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.cpu.cp15_write(0, 3, 0, 0, 0x1 | (1u << 6));  // domain 3 client
  s.one(LDR, 0x00900000);
  CHECK(!s.aborted());
}

TEST(mmu_alignment_fault_precedes_translation) {
  M s;
  s.enable();
  s.set_c1(2, true);
  s.one(LDR, 0x00F00002);  // unmapped and unaligned: alignment fault wins (FSR = 1)
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr() & 0xF, 1); CHECK_EQ(s.cpu.far(), 0x00F00002);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.one(LDR, 0x00F00000);  // aligned: translation fault
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr(), 0x5);
}

TEST(mmu_prefetch_abort) {
  M s;
  s.section(8, 0x100, 3);          // VA 0x00800000 -> HI
  s.enable();
  s.bus.write32(HI + 0x10, 0xE3A06005 /* mov r6, #5 */);
  s.bus.write32(HI + 0x14, 0xE1A0F002 /* mov pc, r2 */);
  s.cpu.set_reg(2, 0x00900000);    // unmapped
  s.cpu.set_pc(0x00800010);
  s.cpu.run(2);                    // mov r6; mov pc, r2 (no abort yet: the target is not fetched)
  CHECK_EQ(s.r(6), 5); CHECK_EQ(s.cpu.pc(), 0x00900000);
  CHECK_EQ(s.cpu.pc(), 0x00900000);
  s.cpu.run(1);                    // the fetch of the unmapped address aborts now
  CHECK_EQ(s.cpu.pc(), 0x0C); CHECK_EQ(s.cpu.cpsr() & 0x1F, MODE_ABT);
  CHECK_EQ(s.r(14), 0x00900004);
  CHECK_EQ(s.cpu.ifsr(), 0x5);
  CHECK_EQ(s.cpu.far(), 0);        // FAR is only written by data aborts
  // A branch at the end of a mapped section never fetches the unmapped word that follows.
  M t;
  t.section(8, 0x100, 3);
  t.enable();
  t.bus.write32(HI + 0xFFFFC, 0xEAFBFFFF /* b .-0xFFFFC */);  // at VA 0x008FFFFC: jumps back to the start of the mapped section
  t.bus.write32(HI + 0xFFFF8, 0xE1A00000 /* nop */);
  t.cpu.set_pc(0x008FFFF8);
  t.cpu.run(2);
  CHECK_EQ(t.cpu.cpsr() & 0x1F, MODE_SYS);
  CHECK_EQ(t.cpu.pc(), 0x00800000);
}

TEST(mmu_prefetch_permission_fault_user) {
  M s;
  s.section(8, 0x100, 1);   // privileged only
  s.enable();
  s.bus.write32(HI, 0xE1A00000 /* nop */);
  s.cpu.set_cpsr(MODE_USR);
  s.cpu.set_pc(0x00800000);
  s.cpu.run(1);
  CHECK_EQ(s.cpu.pc(), 0x0C); CHECK_EQ(s.cpu.ifsr(), 0xD); CHECK_EQ(s.r(14), 0x00800004);
}

TEST(mmu_fcse_remap) {
  M s;
  // PID = 1: VAs below 32 MB are relocated to 32..64 MB. Map that window onto the RAM.
  s.section(0x20, 0, 3);
  s.section(0x21, 0x100, 3);   // MVA 0x02100000 -> HI
  s.bus.write32(HI + 0x10, 0xFEED);
  s.enable();
  s.cpu.cp15_write(0, 13, 0, 0, 1u << 25);
  CHECK_EQ(s.cpu.fcse_pid(), 1u << 25);
  s.one(LDR, 0x00100010);   // VA 1 MB + 16 -> MVA 0x02100010
  CHECK_EQ(s.r(1), 0xFEED);
  u32 pa;
  CHECK(s.cpu.translate(0x00001000, pa, Access::Read, false)); CHECK_EQ(pa, 0x1000);
  // Addresses at or above 32 MB are not remapped.
  s.section(0x30, 0x100, 3);
  s.bus.write32(HI + 0x20, 0xF00D);
  s.one(LDR, 0x03000020);
  CHECK_EQ(s.r(1), 0xF00D);
  // FAR holds the modified virtual address.
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.one(LDR, 0x00500000);
  CHECK(s.aborted()); CHECK_EQ(s.cpu.far(), 0x02500000);
  // Changing the PID flushes the TLB: with PID 0 VA 0x00100010 is identity mapped again (RAM).
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.cpu.cp15_write(0, 13, 0, 0, 0);
  s.bus.write32(0x180010, 0xABCD);
  s.one(LDR, 0x00180010);
  CHECK_EQ(s.r(1), 0xABCD);
}

TEST(mmu_fcse_pid_two) {
  M s;
  s.section(0x40, 0, 3);       // PID 2: MVA = VA + 64 MB
  s.enable();
  s.cpu.cp15_write(0, 13, 0, 0, 2u << 25);
  s.bus.write32(0x8000, 0x4242);
  s.one(LDR, 0x8000);
  CHECK_EQ(s.r(1), 0x4242);
}

TEST(mmu_tlb_maintenance) {
  M s;
  s.section(8, 0x100, 3);
  s.bus.write32(HI + 0x10, 1);
  s.bus.write32(HI + 0x00100010, 2);
  s.enable();
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 1);
  s.section(8, 0x101, 3);        // change the table behind the TLB's back
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 1);           // stale entry still used
  s.cpu.set_reg(5, 0);
  s.arm({0xEE085F17 /* mcr p15, 0, r5, c8, c7, 0 */});  // invalidate I+D TLB
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 2);
  s.section(8, 0x100, 3);
  s.arm({0xEE085F16 /* mcr p15, 0, r5, c8, c6, 0 */});  // invalidate D TLB
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 1);
  s.section(8, 0x101, 3);
  s.cpu.cp15_write(0, 8, 7, 1, 0x00800010);  // by MVA
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 2);
  // Writing TTBR also flushes.
  s.section(8, 0x100, 3);
  s.cpu.cp15_write(0, 2, 0, 0, TT);
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 1);
}

TEST(mmu_privileged_translated_accesses) {
  M s;
  s.section(8, 0x100, 1);   // privileged only
  s.bus.write32(HI + 0x10, 0x77);
  s.enable();
  s.one(LDR, 0x00800010);
  CHECK_EQ(s.r(1), 0x77);   // plain LDR in privileged mode is allowed
  s.one(0xE4B01000 /* ldrt r1, [r0] */, 0x00800010);  // LDRT checks with user permissions
  CHECK(s.aborted()); CHECK_EQ(s.cpu.dfsr(), 0xD);
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.one(0xE4A01000 /* strt r1, [r0] */, 0x00800010);
  CHECK(s.aborted());
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.section(9, 0x101, 3);
  s.cpu.cp15_write(0, 8, 7, 0, 0);
  s.one(0xE4B01000 /* ldrt r1, [r0] */, 0x00900010);
  CHECK(!s.aborted());
}

TEST(mmu_user_mode_data_abort) {
  M s;
  s.section(8, 0x100, 1);
  s.enable();
  s.cpu.set_cpsr(MODE_USR);
  s.one(LDR, 0x00800000);
  CHECK(s.aborted());
  CHECK_EQ(s.cpu.spsr() & 0x1F, MODE_USR);
  CHECK_EQ(s.cpu.dfsr(), 0xD);
}

TEST(mmu_manager_domain_ignores_ap) {
  M s;
  s.section(8, 0x100, 0);   // AP 0, S=R=0
  s.enable(0x3);            // domain 0 manager
  s.one(STR, 0x00800000, 5);
  CHECK(!s.aborted());
  CHECK_EQ(s.bus.read32(HI), 5);
}

TEST(mmu_tables_read_through_physical_bus) {
  // First-level table placed outside the identity-mapped range works: walks use physical addresses.
  M s;
  for (u32 i = 0; i < 4096; ++i) s.bus.write32(HI + 0x100000 + i * 4, 0);
  s.bus.write32(HI + 0x100000 + 0 * 4, (0u << 20) | (3 << 10) | 0x12);
  s.bus.write32(HI + 0x100000 + 5 * 4, (0u << 20) | (3 << 10) | 0x12);   // VA 5 MB -> PA 0
  s.cpu.cp15_write(0, 2, 0, 0, HI + 0x100000);
  s.cpu.cp15_write(0, 3, 0, 0, 1);
  s.cpu.cp15_write(0, 1, 0, 0, s.cpu.c1() | 1);
  s.bus.write32(0x1234 * 4, 0x4321);
  s.one(LDR, 0x00500000 + 0x1234 * 4);
  CHECK_EQ(s.r(1), 0x4321);
}

TEST(mmu_abort_leaves_base_and_registers_unchanged) {
  M s;
  s.enable();
  // LDR with writeback to an unmapped page: base register is restored (not updated).
  s.cpu.set_reg(0, 0x00A00000 - 4);
  s.cpu.set_reg(1, 0x1111);
  s.one(0xE5B01008 /* ldr r1, [r0, #8]! */, 0x00A00000 - 4, 0x1111);
  CHECK(s.aborted());
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 0), 0x00A00000 - 4);
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 1), 0x1111);
  // LDM crossing into an unmapped section: no register is modified.
  s.cpu.set_cpsr(MODE_SYS | PSR_I | PSR_F);
  s.cpu.set_reg(2, 0x22);
  s.cpu.set_reg(3, 0x33);
  s.bus.write32(CODE, 0xE8B0000C /* ldmia r0!, {r2, r3} */);
  s.cpu.set_reg(0, 0x001FFFFC);  // first word is mapped, the second falls in an unmapped section
  s.cpu.set_pc(CODE);
  s.cpu.run(1);
  CHECK(s.aborted());
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 0), 0x001FFFFC);
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 2), 0x22);
  CHECK_EQ(s.cpu.banked_reg(MODE_SYS, 3), 0x33);
}

// The two instructions after an MMU-enabling MCR were already fetched with the old (physical) translation.
TEST(mmu_enable_pipeline_skew) {
  M s;
  s.section(0, 0x100, 3);   // after enabling, VA 0x00000000.. -> HI (physical 0x10000000)
  s.cpu.cp15_write(0, 2, 0, 0, TT);
  s.cpu.cp15_write(0, 3, 0, 0, 1);
  // Physical code: mcr c1 (MMU on); mov r5,#1; mov r6,#2; mov r7,#3
  s.put(CODE, {0xEE010F10 /* mcr p15,0,r0,c1,c0,0 */, 0xE3A05001, 0xE3A06002, 0xE3A07003});
  // Code seen through the new mapping at the same VA
  s.bus.write32(HI + CODE + 12, 0xE3A07009 /* mov r7,#9 */);
  s.bus.write32(HI + CODE + 8, 0xE3A06008);
  s.cpu.set_reg(0, s.cpu.c1() | 1);
  s.cpu.set_pc(CODE);
  s.cpu.run(4);
  CHECK_EQ(s.r(5), 1); CHECK_EQ(s.r(6), 2);  // old translation for the two instructions after the MCR
  CHECK_EQ(s.r(7), 9);                        // new translation afterwards
}
