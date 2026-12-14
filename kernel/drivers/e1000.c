/* Polled Intel 82540EM / 82545EM Ethernet, legacy descriptors, no offloads. */
#include <echos/nic.h>
#include <echos/pci.h>
#include <echos/kprintf.h>
#include <echos/vmm.h>

enum {
    CTRL = 0, STATUS = 8, IMC = 0xd8, RCTL = 0x100, TCTL = 0x400, TIPG = 0x410,
    RDBAL = 0x2800, RDT = 0x2818, TDBAL = 0x3800, TDT = 0x3818,
    MTA = 0x5200, RAL = 0x5400, RAH = 0x5404, MMIO_SIZE = 0x6000,
    COUNT = 32, BUFFER = 2048, DONE = 1, END_PACKET = 2
};

struct rx_desc {
    uint64_t address;
    uint16_t length, checksum;
    uint8_t status, errors;
    uint16_t special;
};
struct tx_desc {
    uint64_t address;
    uint16_t length;
    uint8_t cso, command, status, css;
    uint16_t special;
};
_Static_assert(sizeof(struct rx_desc) == 16 && sizeof(struct tx_desc) == 16,
               "Intel legacy descriptor size");

/* The kernel image is physically contiguous. A buffer never spans a page.
 * Descriptors and packet storage remain pinned for the lifetime of the NIC. */
static volatile struct rx_desc rx[COUNT] __attribute__((aligned(4096)));
static volatile struct tx_desc tx[COUNT] __attribute__((aligned(4096)));
static uint8_t rx_data[COUNT][BUFFER] __attribute__((aligned(4096)));
static uint8_t tx_data[COUNT][BUFFER] __attribute__((aligned(4096)));
static volatile uint32_t *regs;
static struct nic_stats stats = {.rx_descriptors = COUNT};
static uint8_t address[6];
static unsigned rx_head, tx_tail;
static bool dropping;

static inline uint32_t read_reg(unsigned reg) { return regs[reg / 4]; }
static inline void write_reg(unsigned reg, uint32_t value) { regs[reg / 4] = value; }

/* DBAL, DBAH, DLEN, DH and DT have identical offsets in each queue. */
static void set_ring(unsigned reg, uint64_t physical, unsigned tail) {
    write_reg(reg, (uint32_t)physical);
    write_reg(reg + 4, (uint32_t)(physical >> 32));
    write_reg(reg + 8, COUNT * 16);
    write_reg(reg + 16, 0);
    write_reg(reg + 24, tail);
}

static bool init(void) {
    const struct pci_device *dev = NULL;
    for (uint64_t i = 0; i < pci_device_count(); i++) {
        const struct pci_device *d = pci_device_at(i);
        if (d && d->vendor_id == 0x8086 &&
            (d->device_id == 0x100e || d->device_id == 0x100f)) {
            dev = d;
            break;
        }
    }
    if (!dev || !dev->bar_count || dev->bars[0].is_io ||
        !dev->bars[0].base || dev->bars[0].size < MMIO_SIZE) return false;

    uint64_t r = vmm_virt_to_phys((uint64_t)rx);
    uint64_t t = vmm_virt_to_phys((uint64_t)tx);
    if (!r || !t) return false;
    for (unsigned i = 0; i < COUNT; i++) {
        rx[i].address = vmm_virt_to_phys((uint64_t)rx_data[i]);
        tx[i].address = vmm_virt_to_phys((uint64_t)tx_data[i]);
        if (!rx[i].address || !tx[i].address) return false;
        tx[i].status = DONE;
    }
    regs = (volatile uint32_t *)vmm_map_mmio(dev->bars[0].base, MMIO_SIZE);
    if (!regs) return false;
    struct pci_address pci = {dev->bus, dev->slot, dev->function};
    uint16_t command = pci_config_read16(pci, 4);
    pci_config_write32(pci, 4, command | 2u);
    write_reg(IMC, 0xffffffffu);
    write_reg(RCTL, 0);
    write_reg(TCTL, 0);
    uint32_t low = read_reg(RAL), high = read_reg(RAH);
    if ((low & 1) || (!low && !(high & 0xffff))) {
        pci_config_write32(pci, 4, command);
        return false;
    }
    for (unsigned i = 0; i < 4; i++) address[i] = low >> (8 * i);
    address[4] = high;
    address[5] = high >> 8;
    write_reg(RAH, (high & 0xffff) | (1u << 31));
    for (unsigned i = 0; i < 128; i++) write_reg(MTA + 4*i, 0);
    write_reg(CTRL, read_reg(CTRL) | (1u << 6)); /* Set Link Up */
    set_ring(RDBAL, r, COUNT - 1);
    set_ring(TDBAL, t, 0);
    write_reg(TIPG, 10 | (8 << 10) | (6 << 20));
    pci_config_write32(pci, 4, command | 6u); /* memory and bus master */
    write_reg(TCTL, 2 | 8 | (15 << 4) | (64 << 12)); /* enable, pad short frames */
    write_reg(RCTL, 2 | (1 << 15) | (1 << 26));     /* broadcast, strip FCS */
    kprintf("E1000       : Intel 8086:%04x, %u descriptors resident, MAC "
            "%02x:%02x:%02x:%02x:%02x:%02x\n", dev->device_id, COUNT,
            address[0], address[1], address[2], address[3], address[4], address[5]);
    return true;
}

static bool link_up(void) { return (read_reg(STATUS) & 2) != 0; }

static uint64_t mac(uint8_t *out) {
    for (unsigned i = 0; i < 6; i++) out[i] = address[i];
    return 6;
}

static int send(const void *data, uint64_t length) {
    if (!data || !length || length > BUFFER) return -1;
    unsigned i = tx_tail;
    if (!(__atomic_load_n(&tx[i].status, __ATOMIC_ACQUIRE) & DONE)) {
        stats.tx_busy++;
        return -1;
    }
    if (tx[i].length) stats.tx_reclaimed++;
    const uint8_t *src = data;
    for (unsigned j = 0; j < length; j++) tx_data[i][j] = src[j];
    tx[i].length = length;
    tx[i].command = 0x0b; /* end of packet, insert FCS, report status */
    tx[i].status = 0;
    tx_tail = (i + 1) % COUNT;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    write_reg(TDT, tx_tail);
    stats.tx_packets++;
    return (int)length;
}

static int recv(void *buffer, uint64_t capacity) {
    unsigned i = rx_head;
    uint8_t flags = __atomic_load_n(&rx[i].status, __ATOMIC_ACQUIRE);
    if (!(flags & DONE)) return 0;
    unsigned len = rx[i].length;
    /* Never pass the last fragment of a discarded frame up as a new frame. */
    if (dropping || !(flags & END_PACKET) || rx[i].errors || !len ||
        len > BUFFER || len > capacity) {
        stats.rx_dropped++;
        if (len > capacity) stats.rx_truncated++;
        len = 0;
    } else {
        uint8_t *dst = buffer;
        for (unsigned j = 0; j < len; j++) dst[j] = rx_data[i][j];
        stats.rx_packets++;
    }
    dropping = !(flags & END_PACKET);
    rx[i].status = 0;
    rx_head = (i + 1) % COUNT;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    write_reg(RDT, i);
    return len ? (int)len : -1;
}

const struct nic_driver e1000_nic = {
    .kind = ECHOS_NIC_E1000, .init = init, .link_up = link_up, .mac = mac,
    .send = send, .recv = recv, .stats = &stats,
};
