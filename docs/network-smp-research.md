# RTL8111/8168, e1000 ve SMP kapsamı

## Donanım profilleri

Realtek'in `RTL8111/8168/8211/8411 PCI Express Gigabit Ethernet Controller` adı en yaygın olarak PCI `10ec:8168` aygıtına karşılık gelir; aile içinde `10ec:8161` de bulunur. `10ec:8169` eski RTL8169 ailesidir. `10ec:8136` RTL810x Fast Ethernet, `10ec:8125/8126/8127` ise ayrı daha yeni nesillerdir ve RTL8111 sürücüsüne gelişigüzel eklenmemelidir [1].

PCI kimliği tek başına silikon/revizyonu belirlemez. Linux `r8169` sürücüsü XID/MAC sürümüne göre farklı başlatma ve PHY yolları kullanır; bazı modeller firmware gerektirir [2]. Bu nedenle whitelist dışındaki XID'lerde NIC register'larına reset veya DMA yazımı yapılmamalıdır. OSDev RTL8169S/RTL8110S rehberi 16-byte descriptor, OWN/EOR alanı, ring hizalaması ve fiziksel DMA adresleri hakkında yararlı başlangıç bilgisi verir; eski yongalara odaklandığından modern RTL8111H/8168H doğrulaması yerine geçmez [3]. Realtek ürün sayfası RTL8111H(S)-CG'yi PCIe Gigabit MAC+PHY olarak tanımlar [4].

QEMU e1000 ayrı ve test edilebilir bir hedeftir. Intel 8254x kılavuzu descriptor ve ring davranışının kaynağıdır; MIT JOS laboratuvarı QEMU 82540EM üzerinde BAR0/MMIO ve DMA kullanımını örnekler [5] [6]. QEMU RTL8139 emülasyonu gerçek RTL8111/8168 donanım testi değildir.

## SMP durumu ve güvenli sıra

Limine MP/MADT CPU keşfi ve AP bring-up mevcuttur. Scheduler `current_thread`, tick ve reschedule alanlarını per-CPU duruma taşımıştır; buna rağmen AP'ler scheduler'a katılmaz ve idle durumda kalır. Per-CPU state tek başına güvenli SMP scheduling değildir. AP run queue/affinity, LAPIC timer, reschedule IPI, context-switch ve TLB shootdown protokolü ile process, PMM, heap ve VFS yapıları için kilitleme gerekir [7] [8]. Bunlar ve QEMU `-smp 2/4` stres testleri tamamlanmadan AP'lerde kullanıcı ya da kernel thread çalıştırılmamalıdır.

## NPKernel uygulama durumu (2026-10-17)

RTL8168 sürücüsü yalnız `(XID & 0x7c8) == 0x380`, MAC version 17, RTL8168B/RTL8111B profilini kabul eder. Desteklenen profil için bounded reset, MAC adresi okuma, DMA RX/TX halkaları ve ortak `netdev` Ethernet frame callback'leri uygulanmıştır. Bilinmeyen XID salt-okunur olarak reddedilir. `make test-r8169-xid`, `make test-netdev`, tam kernel/ISO build'i ve `make check` geçti. RTL8168B gerçek kartta test edilmedi; PHY/link ve paket I/O doğrulaması açık kalıyor.

QEMU 82540EM e1000 kaydı, BAR0/MMIO ile RX/TX ve lwIP'e kadar frame akışı doğrulandı. QEMU user-mode PCAP'inde DHCP Discover/Offer/Request/ACK görüldü, fakat IPv4 lease'in bağlandığı veya TCP/UDP uygulama bağlantısı kurulduğu doğrulanmadı. Ayrıntılı sonuç [network-stack-research.md](network-stack-research.md) dosyasındadır.

SMP scheduler'ı BSP-only bırakılmıştır. AP'lerde aktif scheduling, per-CPU sıra yönetimi ve paylaşılmış kernel tablolarının kilitlenmesi bu değişiklikte tamamlanmadı.

## References

[1]: https://pci-ids.ucw.cz/read/PC/10ec "PCI ID Repository: Realtek 10ec devices"
[2]: https://raw.githubusercontent.com/torvalds/linux/master/drivers/net/ethernet/realtek/r8169_main.c "Linux upstream r8169 driver"
[3]: https://wiki.osdev.org/RTL8169 "OSDev Wiki: RTL8169S/RTL8110S programming guide"
[4]: https://www.realtek.com/Product/Index?id=3959&cate_id=786 "Realtek RTL8111H(S)-CG product page"
[5]: https://www.intel.com/content/dam/doc/manual/pci-pci-x-family-gbe-controllers-software-dev-manual.pdf "Intel 8254x Gigabit Ethernet Controller Software Developer’s Manual"
[6]: https://pdos.csail.mit.edu/6.1810/2022/labs/net.html "MIT JOS Lab 6: QEMU e1000"
[7]: https://uefi.org/specs/ACPI/6.5/05_ACPI_Software_Programming_Model.html "UEFI Forum ACPI 6.5: MADT"
[8]: https://www.intel.com/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-system-programming-manual-325384.pdf "Intel 64 and IA-32 Architectures Software Developer’s Manual"
