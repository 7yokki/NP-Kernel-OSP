# AHCI implementation research notes

## Findings relevant to NPKernel

- AHCI is a PCI mass-storage function. Class `01h`, subclass `06h`, programming interface `01h` identifies a standards-based AHCI HBA; PCI BAR5 (`ABAR`) points to the HBA MMIO register window. Intel AHCI 1.3.1 defines these IDs and register layout [1].
- The HBA exposes global capability and implemented-port registers, followed by per-port registers. The OS must discover implemented ports and configure each selected port's command-list and received-FIS DMA memory before issuing commands [1] [2].
- AHCI commands are described by a command header, a command table containing a host-to-device FIS, and PRDT entries describing physical data buffers. The HBA bus-masters data to/from system memory; using virtual addresses in PRDT is not valid [1] [2].
- Start/stop ordering matters: FIS receive and command-list engines have running status bits. Software must stop engines and wait for the corresponding status to clear before changing bases; it must configure buffers before restarting engines [1].
- For a first kernel slice, use bounded polling, one command slot at a time, a single supported SATA ATA disk port, and conservative DMA buffers. Do not claim NCQ, ATAPI, hotplug, interrupts, or broad hardware support unless implemented and tested.

## Scope decision for this implementation

The kernel's existing ATA PIO interface is retained as a fallback. The AHCI DMA driver exposes the same sector read/write contract through the generic block layer, allowing the fixed-region NPKFS to operate over either backend. VFS/NPKFS preserve the current initramfs read-only model and make persistent write errors visible rather than reporting false success.

## Implemented and verified scope

- PCI class/subclass/prog-if discovery, BAR5 MMIO mapping, AHCI enablement and bounded BIOS/OS handoff; the AHCI backend registers at higher priority than legacy ATA PIO in the generic block layer.
- One SATA ATA disk port, DMA IDENTIFY and LBA28 READ DMA / WRITE DMA / FLUSH CACHE EXT commands, with one command slot, bounded polling, PRDT validation, start/stop ordering, and conservative quarantine if the engine cannot be stopped safely.
- NPKFS now submits all reads/writes through the block abstraction. Data is flushed before metadata commit; failures disable further persistent writes, while an inode-reserved-byte checksum detects stale/corrupt file data when loaded. Per-inode cached contents are shared across open descriptors and serialized by a filesystem lock.
- `make test-ahci-qemu` boots QEMU Q35 with an AHCI SATA disk, writes persistent NPKFS files, terminates the VM, then boots the same disk and reads/copies a persisted file. `make test-bash-qemu` independently covers the PC/ATA PIO fallback.

Not implemented: ATAPI, NCQ, AHCI interrupts, hotplug, multiple disks/controllers, LBA48, NVMe, IOMMU/DMA remapping, a multi-partition scheme, fully journaled file data, or power-loss atomicity. QEMU coverage does not replace testing on physical HBA/controller hardware.

## References

[1]: https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/serial-ata-ahci-spec-rev1-3-1.pdf "Intel Serial ATA AHCI Specification, Revision 1.3.1"
[2]: https://wiki.osdev.org/AHCI "OSDev Wiki: AHCI"
