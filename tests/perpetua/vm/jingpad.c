/*
 * A stand-in for the JingPad A1, for tests of its kernel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * What is real: the memory map, the interrupt controller at its address, the
 * CPU numbers, the start at EL2 with PSCI behind SMC, and what U-Boot does last
 * (it jumps to a raw Image at 0x80080000 with the device tree in x0).
 *
 * What is a model: the PMIC behind its ADI bus, with a watchdog that runs, a
 * restart and a power-off; the UART; the I2C controller of the SC2703; the
 * interrupts of the display controller and the FIFO flags of the DSI host.
 *
 * Everything else is a file of registers that read back what was written, and
 * that start as the "state" file says. No UFS, no USB, no radio, no panel, no
 * GPU. So a kernel gets as far as its initramfs, and every register that it
 * writes on the way is in the "log" file.
 *
 *   -M jingpad,state=FILE,log=FILE,ram-dump=FILE  -kernel Image -dtb TREE
 *   -initrd RAMDISK [-M kernel-addr=,dt-addr=,initrd-addr= for a kexec]
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qobject/qlist.h"
#include "qemu/error-report.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "chardev/char-fe.h"
#include "hw/arm/bsa.h"
#include "hw/arm/machines-qom.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/irq.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/intc/arm_gicv3_common.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/runstate.h"
#include "system/system.h"
#include "target/arm/cpu-qom.h"
#include "target/arm/cpu.h"

#define TYPE_JINGPAD_MACHINE MACHINE_TYPE_NAME("jingpad")
OBJECT_DECLARE_SIMPLE_TYPE(JingpadState, JINGPAD_MACHINE)

#define NUM_CPUS        8
#define NUM_SPIS        192
#define RAM_BASE        0x80000000ULL
/* The device tree of the tablet leaves the last page out. */
#define RAM_SIZE        (8 * GiB)
#define GICD_BASE       0x12000000
#define GICR_BASE       0x12040000
/* All blocks of the SoC that have registers, less the ones above. */
#define REGS_BASE       0x20000000ULL
#define REGS_SIZE       0x60000000ULL
/* On-chip memory that the sensor hub shares. */
#define IRAM_SIZE       (64 * KiB)
/* Where U-Boot itself runs. The last thing it does is a jump from there. */
#define STUB_ADDR       0x9f000000ULL
/* The persistent log of the tablet's kernels. */
#define RAMOOPS_BASE    0x100100000ULL
#define RAMOOPS_SIZE    (2 * MiB)

#define SPI_UART1       3
#define SPI_DPU         27

#define UART1           0x70100000
#define UART_TXD        0x00
#define UART_RXD        0x04
#define UART_STS1       0x0c
#define UART_IEN        0x10
#define UART_IMSR       0x2c
#define UART_RX_FULL    BIT(0)
#define UART_TX_EMPTY   BIT(1)

#define ADI             0x32100000
#define ADI_SLAVE       (ADI + 0x20000)
#define ADI_SLAVE_SIZE  0x20000
#define ADI_RD_CMD      (ADI + 0x28)
#define ADI_RD_DATA     (ADI + 0x2c)
#define ADI_FIFO_STS    (ADI + 0x30)
#define ADI_FIFO_EMPTY  BIT(10)

#define WDG_LOAD_LOW    0x40
#define WDG_LOAD_HIGH   0x44
#define WDG_CTRL        0x48
#define WDG_CNT_LOW     0x58
#define WDG_CNT_HIGH    0x5c
#define WDG_LOCK        0x60
#define WDG_KEY         0xe551
#define WDG_RUN         BIT(1)
#define WDG_RST         BIT(3)
#define WDG_HZ          32768
#define PMIC_PWR_PD_HW  0x1820
#define PMIC_RST_STATUS 0x1bac

#define HWLOCK          0x32500000
#define HWLOCK_TOKENS   (HWLOCK + 0x800)

#define HWI2C           0x32370000
#define HWI2C_CMD_WR    (HWI2C + 0x134)
#define HWI2C_DAT_WR    (HWI2C + 0x138)
#define HWI2C_RD_CMD    (HWI2C + 0x13c)
#define HWI2C_RD_DATA   (HWI2C + 0x140)
#define SC2703_DISPLAY  0x4b

#define GPIO_BANK3      0x32070180 /* lines 48 to 63 */
#define PANEL_RESET_N   BIT(2)     /* line 50 */

#define DPU             0x20300000
#define DPU_CTRL        (DPU + 0x04)
#define DPU_INT_EN      (DPU + 0x1e0)
#define DPU_INT_CLR     (DPU + 0x1e4)
#define DPU_INT_STS     (DPU + 0x1e8)
#define DPU_INT_RAW     (DPU + 0x1ec)
#define DPU_RUN         BIT(0)
#define DPU_STOP        BIT(1)
#define DPU_UPDATE      BIT(2)
#define DPU_INT_DONE    BIT(0)
#define DPU_INT_TE      BIT(1)
#define DPU_INT_UPDATED BIT(4)
#define DPU_INT_VSYNC   BIT(5)
#define DPU_FRAME_NS    (NANOSECONDS_PER_SECOND * 10 / 496)

#define DSI             0x20400000
#define DSI_CMD_STATUS  (DSI + 0x98)
#define DSI_PHY_STATUS  (DSI + 0x9c)

/* Gate banks with a set and a clear alias, 0x1000 and 0x2000 above. */
static const uint32_t alias_banks[] = {
    0x20100000, 0x21040000, 0x32090000, 0x32280000, 0x60100000, 0x71000000,
};

struct JingpadState {
    MachineState parent_obj;

    char *state_path, *log_path, *dump_path;
    uint64_t kernel_addr, dt_addr, initrd_addr;

    MemoryRegion regs, iram;
    GHashTable *values;
    FILE *log;
    CharFrontend uart;
    uint8_t rx;
    bool rx_full;
    qemu_irq spi[NUM_SPIS];

    uint16_t pmic[ADI_SLAVE_SIZE / 4];
    uint32_t adi_rd;
    int64_t wdg_start;
    uint32_t wdg_ticks;
    QEMUTimer *wdg_timer;

    uint8_t sc2703[128][256];
    uint32_t i2c_wr, i2c_rd;

    bool scanning;
    uint32_t dpu_raw;
    QEMUTimer *dpu_timer;
    Notifier shutdown;
};

static uint32_t peek(JingpadState *s, uint32_t addr)
{
    return GPOINTER_TO_UINT(g_hash_table_lookup(s->values,
                                                GUINT_TO_POINTER(addr)));
}

static void poke(JingpadState *s, uint32_t addr, uint32_t value)
{
    g_hash_table_insert(s->values, GUINT_TO_POINTER(addr),
                        GUINT_TO_POINTER(value));
}

static void G_GNUC_PRINTF(2, 3) note(JingpadState *s, const char *fmt, ...)
{
    int64_t us = qemu_clock_get_us(QEMU_CLOCK_VIRTUAL);
    va_list ap;

    if (!s->log) {
        return;
    }
    fprintf(s->log, "%" PRId64 ".%06" PRId64 " ", us / 1000000, us % 1000000);
    va_start(ap, fmt);
    vfprintf(s->log, fmt, ap);
    va_end(ap);
    fputc('\n', s->log);
    fflush(s->log);
}

static void dump_ram(JingpadState *s)
{
    g_autofree uint8_t *data = g_malloc(RAMOOPS_SIZE);
    g_autoptr(GError) err = NULL;

    if (!s->dump_path) {
        return;
    }
    address_space_read(&address_space_memory, RAMOOPS_BASE,
                       MEMTXATTRS_UNSPECIFIED, data, RAMOOPS_SIZE);
    if (!g_file_set_contents(s->dump_path, (char *)data, RAMOOPS_SIZE, &err)) {
        error_report("%s", err->message);
    }
}

static void on_shutdown(Notifier *n, void *opaque)
{
    dump_ram(container_of(n, JingpadState, shutdown));
}

/* --- PMIC ----------------------------------------------------------------- */

static void wdg_expired(void *opaque)
{
    JingpadState *s = opaque;

    if (s->pmic[WDG_CTRL / 4] & WDG_RST) {
        note(s, "pmic watchdog reset, reset status 0x%02x",
             s->pmic[PMIC_RST_STATUS / 4]);
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

static uint32_t wdg_left(JingpadState *s)
{
    int64_t ran;

    if (!(s->pmic[WDG_CTRL / 4] & WDG_RUN)) {
        return s->wdg_ticks;
    }
    ran = muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->wdg_start,
                   WDG_HZ, NANOSECONDS_PER_SECOND);
    return ran < s->wdg_ticks ? s->wdg_ticks - ran : 0;
}

static void wdg_restart(JingpadState *s)
{
    s->wdg_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->wdg_ticks = s->pmic[WDG_LOAD_HIGH / 4] << 16 | s->pmic[WDG_LOAD_LOW / 4];
    if (s->pmic[WDG_CTRL / 4] & WDG_RUN) {
        timer_mod(s->wdg_timer, s->wdg_start +
                  muldiv64(s->wdg_ticks, NANOSECONDS_PER_SECOND, WDG_HZ));
    } else {
        timer_del(s->wdg_timer);
    }
}

static uint16_t pmic_read(JingpadState *s, uint32_t reg)
{
    switch (reg) {
    case WDG_CNT_LOW:
        return wdg_left(s) & 0xffff;
    case WDG_CNT_HIGH:
        return wdg_left(s) >> 16;
    default:
        return s->pmic[reg / 4];
    }
}

static void pmic_write(JingpadState *s, uint32_t reg, uint16_t value)
{
    uint16_t old = s->pmic[reg / 4];

    note(s, "pmic %04x = %04x", reg, value);
    if (reg >= WDG_LOAD_LOW && reg < WDG_LOCK &&
        s->pmic[WDG_LOCK / 4] != WDG_KEY) {
        note(s, "pmic watchdog is locked, write ignored");
        return;
    }
    s->pmic[reg / 4] = value;
    switch (reg) {
    case WDG_LOAD_LOW:
        /* The low half loads the counter. */
        wdg_restart(s);
        break;
    case WDG_CTRL:
        if ((old ^ value) & WDG_RUN) {
            wdg_restart(s);
        }
        break;
    case PMIC_PWR_PD_HW:
        if (value & 1) {
            note(s, "pmic power off");
            qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
        }
        break;
    }
}

/* --- UART ----------------------------------------------------------------- */

static uint32_t uart_pending(JingpadState *s)
{
    return peek(s, UART1 + UART_IEN) &
           (UART_TX_EMPTY | (s->rx_full ? UART_RX_FULL : 0));
}

static void uart_update(JingpadState *s)
{
    qemu_set_irq(s->spi[SPI_UART1], uart_pending(s) != 0);
}

static int uart_can_receive(void *opaque)
{
    JingpadState *s = opaque;

    return !s->rx_full;
}

static void uart_receive(void *opaque, const uint8_t *buf, int size)
{
    JingpadState *s = opaque;

    s->rx = buf[0];
    s->rx_full = true;
    uart_update(s);
}

/* --- display -------------------------------------------------------------- */

static void dpu_update(JingpadState *s)
{
    qemu_set_irq(s->spi[SPI_DPU],
                 (s->dpu_raw & peek(s, DPU_INT_EN)) != 0);
}

/*
 * The display controller makes VSYNC. TE comes from the panel, which goes on
 * after the controller has stopped, for as long as it is out of reset.
 */
static void dpu_frame(void *opaque)
{
    JingpadState *s = opaque;

    if (s->scanning) {
        s->dpu_raw |= DPU_INT_VSYNC;
    }
    if (peek(s, GPIO_BANK3) & PANEL_RESET_N) {
        s->dpu_raw |= DPU_INT_TE;
    }
    dpu_update(s);
    timer_mod(s->dpu_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              DPU_FRAME_NS);
}

/*
 * The driver sets one bit and writes back the others that it read. STOP and
 * UPDATE are orders and read as 0. RUN stays, and STOP is the stronger one.
 */
static void dpu_control(JingpadState *s, uint32_t value)
{
    if (value & DPU_STOP) {
        s->scanning = false;
        s->dpu_raw |= DPU_INT_DONE;
    }
    if (value & DPU_UPDATE) {
        s->dpu_raw |= DPU_INT_UPDATED;
    }
    if ((value & (DPU_RUN | DPU_STOP)) == DPU_RUN) {
        s->scanning = true;
    }
    poke(s, DPU_CTRL, s->scanning ? DPU_RUN : 0);
    dpu_update(s);
}

/* --- registers ------------------------------------------------------------ */

static uint8_t sc2703_read(JingpadState *s, uint32_t cmd)
{
    uint8_t dev = (cmd >> 10) & 0x7f, reg = cmd >> 2;

    /* The display group is active and power-good as soon as it is enabled. */
    if (dev == SC2703_DISPLAY && reg == 0x09) {
        return s->sc2703[dev][0x08] & 1 ? 0x11 : 0;
    }
    return s->sc2703[dev][reg];
}

static uint64_t regs_read(void *opaque, hwaddr offset, unsigned size)
{
    JingpadState *s = opaque;
    uint32_t addr = REGS_BASE + offset;

    if (addr >= HWLOCK_TOKENS && addr < HWLOCK_TOKENS + 0x80) {
        return 0; /* free */
    }
    switch (addr & ~3) {
    case UART1 + UART_STS1:
        return s->rx_full;
    case UART1 + UART_RXD:
        s->rx_full = false;
        uart_update(s);
        qemu_chr_fe_accept_input(&s->uart);
        return s->rx;
    case UART1 + UART_IMSR:
        return uart_pending(s);
    case ADI_RD_DATA:
        return (s->adi_rd >> 2 & 0x7fff) << 16 | pmic_read(s, s->adi_rd);
    case ADI_FIFO_STS:
        return ADI_FIFO_EMPTY;
    case HWI2C_RD_DATA:
        return sc2703_read(s, s->i2c_rd);
    case DPU_INT_RAW:
        return s->dpu_raw;
    case DPU_INT_STS:
        return s->dpu_raw & peek(s, DPU_INT_EN);
    case DSI_CMD_STATUS:
        return 0x2a; /* all FIFOs empty */
    case DSI_PHY_STATUS:
        return 0x2;  /* locked */
    default:
        return peek(s, addr & ~3) >> (8 * (addr & 3));
    }
}

static bool alias_write(JingpadState *s, uint32_t addr, uint32_t value)
{
    for (int i = 0; i < ARRAY_SIZE(alias_banks); i++) {
        uint32_t off = addr - alias_banks[i];

        if (addr < alias_banks[i] || off < 0x1000 || off >= 0x3000) {
            continue;
        }
        addr = alias_banks[i] + (off & 0xfff);
        value = off < 0x2000 ? peek(s, addr) | value : peek(s, addr) & ~value;
        note(s, "mmio %08x = %08x (alias)", addr, value);
        poke(s, addr, value);
        return true;
    }
    return false;
}

static void regs_write(void *opaque, hwaddr offset, uint64_t value,
                       unsigned size)
{
    JingpadState *s = opaque;
    uint32_t addr = REGS_BASE + offset;

    if (addr >= ADI_SLAVE && addr < ADI_SLAVE + ADI_SLAVE_SIZE) {
        pmic_write(s, addr - ADI_SLAVE, value);
        return;
    }
    if (addr == UART1 + UART_TXD) {
        uint8_t ch = value;

        qemu_chr_fe_write_all(&s->uart, &ch, 1);
        return;
    }
    if (addr == ADI_RD_CMD) {
        s->adi_rd = value & (ADI_SLAVE_SIZE - 1) & ~3;
        return;
    }
    if (addr >= HWLOCK && addr < HWLOCK + 0x10000) {
        return;
    }
    if (alias_write(s, addr, value)) {
        return;
    }
    note(s, "mmio %08x = %08x", addr, (uint32_t)value);
    poke(s, addr, value);
    switch (addr) {
    case UART1 + UART_IEN:
        uart_update(s);
        break;
    case HWI2C_CMD_WR:
        s->i2c_wr = value;
        break;
    case HWI2C_DAT_WR:
        note(s, "sc2703 %02x:%02x = %02x", s->i2c_wr >> 10 & 0x7f,
             s->i2c_wr >> 2 & 0xff, (uint32_t)value & 0xff);
        s->sc2703[s->i2c_wr >> 10 & 0x7f][s->i2c_wr >> 2 & 0xff] = value;
        break;
    case HWI2C_RD_CMD:
        s->i2c_rd = value;
        break;
    case DPU_CTRL:
        dpu_control(s, value);
        break;
    case DPU_INT_CLR:
        s->dpu_raw &= ~value;
        dpu_update(s);
        break;
    case DPU_INT_EN:
        dpu_update(s);
        break;
    }
}

static const MemoryRegionOps regs_ops = {
    .read = regs_read,
    .write = regs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/*
 * One register per line: "mmio ADDRESS VALUE", "pmic REGISTER VALUE",
 * "sc2703 DEVICE REGISTER VALUE", all in hex, or "scanning". # starts a comment.
 */
static void load_state(JingpadState *s)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;

    if (!s->state_path) {
        return;
    }
    if (!g_file_get_contents(s->state_path, &text, NULL, &err)) {
        error_report("%s", err->message);
        exit(1);
    }
    lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        char *line = g_strstrip(g_strdelimit(lines[i], "#", '\0'));
        unsigned a, b, c;

        if (!*line) {
            continue;
        } else if (sscanf(line, "mmio %x %x", &a, &b) == 2) {
            poke(s, a, b);
        } else if (sscanf(line, "pmic %x %x", &a, &b) == 2 &&
                   a < ADI_SLAVE_SIZE) {
            s->pmic[a / 4] = b;
        } else if (sscanf(line, "sc2703 %x %x %x", &a, &b, &c) == 3 &&
                   a < 128 && b < 256) {
            s->sc2703[a][b] = c;
        } else if (!strcmp(line, "scanning")) {
            s->scanning = true;
        } else {
            error_report("%s:%d: not a register", s->state_path, i + 1);
            exit(1);
        }
    }
}

/* --- machine -------------------------------------------------------------- */

static void cpu_start(void *opaque)
{
    CPUState *cs = opaque;

    cpu_reset(cs);
    if (cs == first_cpu) {
        cpu_set_pc(cs, STUB_ADDR);
    }
}

static void create_cpus(JingpadState *s, DeviceState **cpus)
{
    for (int i = 0; i < NUM_CPUS; i++) {
        /* The big cores are A75, which QEMU does not have. */
        Object *cpu = object_new(i < 4 ? ARM_CPU_TYPE_NAME("cortex-a55") :
                                         ARM_CPU_TYPE_NAME("cortex-a76"));

        object_property_set_int(cpu, "mp-affinity", i << 8, &error_abort);
        object_property_set_int(cpu, "cntfrq", 26000000, &error_abort);
        object_property_set_bool(cpu, "has_el3", false, &error_abort);
        object_property_set_bool(cpu, "has_el2", true, &error_abort);
        object_property_set_int(cpu, "psci-conduit", QEMU_PSCI_CONDUIT_SMC,
                                &error_abort);
        object_property_set_bool(cpu, "start-powered-off", i > 0,
                                 &error_abort);
        object_property_set_link(cpu, "memory", OBJECT(get_system_memory()),
                                 &error_abort);
        qdev_realize(DEVICE(cpu), NULL, &error_fatal);
        cpus[i] = DEVICE(cpu);
    }
}

static void create_gic(JingpadState *s, DeviceState **cpus)
{
    static const int timers[] = {
        [GTIMER_PHYS] = ARCH_TIMER_NS_EL1_IRQ,
        [GTIMER_VIRT] = ARCH_TIMER_VIRT_IRQ,
        [GTIMER_HYP] = ARCH_TIMER_NS_EL2_IRQ,
        [GTIMER_SEC] = ARCH_TIMER_S_EL1_IRQ,
    };
    DeviceState *gic = qdev_new(gicv3_class_name());
    SysBusDevice *bus = SYS_BUS_DEVICE(gic);
    QList *regions = qlist_new();

    qdev_prop_set_uint32(gic, "revision", 3);
    qdev_prop_set_uint32(gic, "num-cpu", NUM_CPUS);
    qdev_prop_set_uint32(gic, "num-irq", NUM_SPIS + GIC_INTERNAL);
    qlist_append_int(regions, NUM_CPUS);
    qdev_prop_set_array(gic, "redist-region-count", regions);
    sysbus_realize_and_unref(bus, &error_fatal);
    sysbus_mmio_map(bus, 0, GICD_BASE);
    sysbus_mmio_map(bus, 1, GICR_BASE);

    for (int i = 0; i < NUM_CPUS; i++) {
        int ppi = NUM_SPIS + i * GIC_INTERNAL;

        for (int t = 0; t < ARRAY_SIZE(timers); t++) {
            qdev_connect_gpio_out(cpus[i], t,
                                  qdev_get_gpio_in(gic, ppi + timers[t]));
        }
        qdev_connect_gpio_out_named(cpus[i], "gicv3-maintenance-interrupt", 0,
            qdev_get_gpio_in(gic, ppi + ARCH_GIC_MAINT_IRQ));
        sysbus_connect_irq(bus, i, qdev_get_gpio_in(cpus[i], ARM_CPU_IRQ));
        sysbus_connect_irq(bus, i + NUM_CPUS,
                           qdev_get_gpio_in(cpus[i], ARM_CPU_FIQ));
        sysbus_connect_irq(bus, i + 2 * NUM_CPUS,
                           qdev_get_gpio_in(cpus[i], ARM_CPU_VIRQ));
        sysbus_connect_irq(bus, i + 3 * NUM_CPUS,
                           qdev_get_gpio_in(cpus[i], ARM_CPU_VFIQ));
    }
    for (int i = 0; i < NUM_SPIS; i++) {
        s->spi[i] = qdev_get_gpio_in(gic, i);
    }
}

static void load_file(const char *path, hwaddr addr, hwaddr end)
{
    if (!path) {
        error_report("jingpad needs -kernel, -dtb and -initrd");
        exit(1);
    }
    load_image_targphys(path, addr, end - addr, &error_fatal);
}

static void jingpad_init(MachineState *machine)
{
    JingpadState *s = JINGPAD_MACHINE(machine);
    MemoryRegion *mem = get_system_memory();
    DeviceState *cpus[NUM_CPUS];
    const uint32_t stub[] = {
        cpu_to_le32(0x580000c0), /* ldr x0, tree */
        cpu_to_le32(0xaa1f03e1), /* mov x1, xzr */
        cpu_to_le32(0xaa1f03e2), /* mov x2, xzr */
        cpu_to_le32(0xaa1f03e3), /* mov x3, xzr */
        cpu_to_le32(0x58000084), /* ldr x4, kernel */
        cpu_to_le32(0xd61f0080), /* br x4 */
        cpu_to_le32(s->dt_addr), cpu_to_le32(s->dt_addr >> 32),
        cpu_to_le32(s->kernel_addr), cpu_to_le32(s->kernel_addr >> 32),
    };

    if (machine->ram_size != RAM_SIZE) {
        error_report("the JingPad A1 has 8 GiB of memory");
        exit(1);
    }
    s->values = g_hash_table_new(NULL, NULL);
    load_state(s);
    if (s->log_path) {
        s->log = fopen(s->log_path, "w");
        if (!s->log) {
            error_report("%s: %s", s->log_path, strerror(errno));
            exit(1);
        }
    }

    memory_region_add_subregion(mem, RAM_BASE, machine->ram);
    memory_region_init_ram(&s->iram, NULL, "jingpad.iram", IRAM_SIZE,
                           &error_fatal);
    memory_region_add_subregion(mem, 0, &s->iram);
    memory_region_init_io(&s->regs, NULL, &regs_ops, s, "jingpad.regs",
                          REGS_SIZE);
    memory_region_add_subregion(mem, REGS_BASE, &s->regs);

    create_cpus(s, cpus);
    create_gic(s, cpus);

    s->wdg_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wdg_expired, s);
    s->dpu_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dpu_frame, s);
    dpu_frame(s);
    if (serial_hd(0)) {
        qemu_chr_fe_init(&s->uart, serial_hd(0), &error_fatal);
        qemu_chr_fe_set_handlers(&s->uart, uart_can_receive, uart_receive,
                                 NULL, NULL, s, NULL, true);
    }

    /* As far as the next thing in memory, so that an overlap is an error. */
    load_file(machine->kernel_filename, s->kernel_addr,
              s->dt_addr > s->kernel_addr ? s->dt_addr : RAM_BASE + RAM_SIZE);
    load_file(machine->dtb, s->dt_addr, s->dt_addr + 2 * MiB);
    load_file(machine->initrd_filename, s->initrd_addr, RAM_BASE + RAM_SIZE);
    rom_add_blob_fixed("jingpad.stub", stub, sizeof(stub), STUB_ADDR);
    for (int i = 0; i < NUM_CPUS; i++) {
        qemu_register_reset(cpu_start, CPU(cpus[i]));
    }
    s->shutdown.notify = on_shutdown;
    qemu_register_shutdown_notifier(&s->shutdown);
}

#define STRING_PROPERTY(name, field)                                          \
    static char *get_##field(Object *obj, Error **errp)                       \
    {                                                                         \
        return g_strdup(JINGPAD_MACHINE(obj)->field);                         \
    }                                                                         \
    static void set_##field(Object *obj, const char *value, Error **errp)     \
    {                                                                         \
        g_free(JINGPAD_MACHINE(obj)->field);                                  \
        JINGPAD_MACHINE(obj)->field = g_strdup(value);                        \
    }
STRING_PROPERTY("state", state_path)
STRING_PROPERTY("log", log_path)
STRING_PROPERTY("ram-dump", dump_path)

static void jingpad_instance_init(Object *obj)
{
    JingpadState *s = JINGPAD_MACHINE(obj);

    /* The fixed addresses of the tablet's U-Boot. */
    s->kernel_addr = 0x80080000;
    s->dt_addr = 0x85400000;
    s->initrd_addr = 0x85500000;
    object_property_add_uint64_ptr(obj, "kernel-addr", &s->kernel_addr,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(obj, "dt-addr", &s->dt_addr,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint64_ptr(obj, "initrd-addr", &s->initrd_addr,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_str(obj, "state", get_state_path, set_state_path);
    object_property_add_str(obj, "log", get_log_path, set_log_path);
    object_property_add_str(obj, "ram-dump", get_dump_path, set_dump_path);
}

static void jingpad_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "JingLing JingPad A1 (partial, for kernel tests)";
    mc->init = jingpad_init;
    mc->min_cpus = NUM_CPUS;
    mc->max_cpus = NUM_CPUS;
    mc->default_cpus = NUM_CPUS;
    mc->default_ram_id = "jingpad.ram";
    mc->default_ram_size = RAM_SIZE;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->no_parallel = true;
}

static const TypeInfo jingpad_types[] = {
    {
        .name = TYPE_JINGPAD_MACHINE,
        .parent = TYPE_MACHINE,
        .class_init = jingpad_class_init,
        .instance_init = jingpad_instance_init,
        .instance_size = sizeof(JingpadState),
        .interfaces = aarch64_machine_interfaces,
    },
};
DEFINE_TYPES(jingpad_types)
