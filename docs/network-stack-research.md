# NPKernel ağ sürücüsü ve TCP/IP araştırması

## Kapsam ve teknik kararlar

İlk doğrulanabilir ağ hedefi QEMU Q35 üzerindeki Intel 82540EM/e1000 PCI `8086:100e` aygıtıdır. Sürücü BAR0 MMIO, PCI bus-mastering ve legacy RX/TX DMA descriptor halkaları kullanır. IRQ/SMP yönlendirmesi tamamlanmadığından ilk dilimde bounded polling tercih edilmiştir. DMA adresleri ve descriptor sahipliği donanım etkinleştirilmeden önce doğrulanmalıdır. Intel 8254x kılavuzu descriptor düzeni, `DD`/`EOP` bitleri ve ring register davranışının temel kaynağıdır [1].

Aygıttan bağımsız `netdev` arayüzü e1000 ve RTL8168 frame callback'lerini aynı yığına bağlar. lwIP 2.1.3, freestanding `NO_SYS=1` event loop içinde Ethernet, ARP, IPv4, ICMP, UDP, TCP, DHCP ve DNS için kullanılır. Bu mod raw API sağlar; tek başına BSD/POSIX socket API'si veya kullanıcı süreçleri için bloklayan socket davranışı sağlamaz [4]. TCP/IP timeout'ları ve NIC RX poll'u interrupt handler dışında çalıştırılmalıdır.

## e1000 ve QEMU

Linux e1000 kaynak kodu aygıt eşleştirme ve descriptor akışı için karşılaştırma kaynağı olarak incelenmiştir; GPL-2.0 kodu NPKernel'e kopyalanmamıştır [2]. Başlangıç desteği QEMU'nun `8086:100e` aygıtıyla sınırlıdır. İlk QEMU testinde MAC register okumaları sıfır döndü; QEMU register tanımı incelendiğinde ilk RAL/RAH çiftinin byte offset'lerinin `0x5400/0x5404` olduğu görüldü. Başlangıç sabitleri `0x0540/0x0544` idi ve bu nedenle düzeltildi [10]. QEMU modeli reset sırasında yapılandırılmış MAC'i RAR'a yazar ve `RAH_AV` bitini ayarlar [8] [9].

QEMU user-mode ağının varsayılan guest adresi `10.0.2.15`, gateway'i `10.0.2.2`, DNS'i `10.0.2.3` ve DHCP sunucusu vardır; ilk testlerde `-netdev user` ve `-device e1000` kullanılabilir [5]. SLIRP'de ICMP kısıtlı olabileceğinden ping tek başına ağ doğrulaması değildir.

## RTL8168/8111

PCI `10ec:8168` kimliği tek bir RTL8111/8168 revizyonunu göstermez. Linux `r8169` kaynak kodu farklı XID/MAC sürümleri için ayrı PHY ve başlatma yolları tanımlar [3]. NPKernel başlangıç whitelist'i yalnız `(XID & 0x7c8) == 0x380`, MAC version 17, RTL8168B/RTL8111B profilini kabul eder. Bilinmeyen XID'de reset veya DMA kurulumu yapılmaz. QEMU RTL8168/8111 emülasyonu sunmadığından gerçek cihaz doğrulaması ayrıca gerekir.

## NPKernel uygulaması ve doğrulama

Ortak `netdev` katmanı e1000 ve whitelist'li RTL8168 için Ethernet frame RX/TX callback'leri sağlar. e1000 sürücüsü QEMU 82540EM'le BAR0/MMIO ve DMA ring kurulumunu tamamlar. lwIP adaptöründe IPv4 çıkışı `etharp_output` üzerinden aynı frame arayüzüne gider. RTL8168B sürücüsü bounded reset, MAC okuma ve RX/TX DMA halkalarını ekler; PHY/link ve paket trafiği gerçek donanımda doğrulanmış değildir.

QEMU `-M q35 -netdev user -device e1000` smoke testinde aygıt kaydı, ilk TX ve RX görüldü. Backend PCAP kaydında DHCP Discover, Offer, Request ve ACK mesajlarının her biri birer kez bulundu. DHCP ACK sonrası IPv4 adresinin bağlandığını veya `/proc/netinfo` üzerinde göründüğünü doğrulayan kayıt alınmadı; dolayısıyla bu test tam Internet erişimi ya da TCP uygulama bağlantısı kanıtlamaz. `make -j2 all`, `make test-netdev`, `make test-r8169-xid` ve `make check` geçti. Test QEMU süresi dolunca `timeout` ile sonlandırıldı.

SMP henüz etkin değildir. AP'ler scheduler çalıştırmıyor; run queue/affinity, APIC timer ve IPI ile paylaşılan PMM/heap/VFS/process yapılarının kilitleri tamamlanmadan AP'lere thread dağıtılmamalıdır. Ağ yığını BSP üzerinde serialleştirilmiş event-loop olarak tutulmalıdır.

## Test basamakları

1. e1000'de QEMU RX/TX frame trafiğini ve ring hata durumlarını doğrula.
2. DHCP adresinin bağlandığını ve `/proc/netinfo` üzerinde göründüğünü doğrula.
3. Kontrollü UDP/DNS ve ardından TCP bağlantısını QEMU host-forward test servisiyle doğrula.
4. RTL8168B için yalnız XID 0x380 profilini gerçek cihazda test et; bilinmeyen XID'nin açılmadığını doğrula.
5. SMP etkinleştirildiğinde ağ yığınını tek CPU'da serialleştir veya uygun kilitlemeyle koru.

## References

[1]: https://www.intel.com/content/dam/doc/manual/pci-pci-x-family-gbe-controllers-software-dev-manual.pdf "Intel 8254x Gigabit Ethernet Controller Software Developer’s Manual"
[2]: https://raw.githubusercontent.com/torvalds/linux/master/drivers/net/ethernet/intel/e1000/e1000_main.c "Linux upstream e1000 driver"
[3]: https://raw.githubusercontent.com/torvalds/linux/master/drivers/net/ethernet/realtek/r8169_main.c "Linux upstream r8169 driver"
[4]: https://www.nongnu.org/lwip/2_1_x/group__lwip__nosys.html "lwIP 2.1 NO_SYS mainloop API"
[5]: https://www.qemu.org/docs/master/system/devices/net.html "QEMU network emulation and user-mode networking"
[6]: https://pdos.csail.mit.edu/6.1810/2022/labs/net.html "MIT JOS Lab 6: QEMU e1000"
[7]: https://pdos.csail.mit.edu/6.1810/2022/readings/8254x_GBe_SDM.pdf "Intel 8254x manual mirror"
[8]: https://raw.githubusercontent.com/qemu/qemu/master/hw/net/e1000.c "QEMU e1000 device model"
[9]: https://raw.githubusercontent.com/qemu/qemu/master/hw/net/e1000x_common.c "QEMU shared e1000 helpers"
[10]: https://raw.githubusercontent.com/qemu/qemu/master/hw/net/e1000x_regs.h "QEMU e1000 register definitions"

## Aşama 1.1 follow-up (2026-12-10)

Kaynak ağacında e1000 → `netdev` → lwIP 2.1.3 raw API akışı ve `NO_SYS=1` worker vardır. DHCP lwIP tarafından dinamik alınır. Worker NIC polling'ini, lwIP input/timeouts'u ve opsiyonel asenkron ICMP gateway self-test'ini yürütür. `/proc/netinfo` link, DHCP IP/mask/gateway ve sayaçları snapshot kilidiyle raporlar. Host `test-netdev` 59 kontrolü kapsar.

Standart shell açık QEMU denemelerinde PCAP DHCP Discover/Offer/Request/ACK içerir; seri çıktıda DHCP bound kaydı ve self-test sonucu çıkmaz. [`network-qemu-20261210-163914.json`](network-qemu-20261210-163914.json) bu koşuda yalnız 5 frame ile DORA yakalar. Ayrı shell kapalı tanılamada DHCP `10.0.2.15/24`, gateway `10.0.2.2` olarak bağlanmış; PCAP gateway ARP request/reply ile eşleşen ICMP Echo Request/Reply göstermiştir. Seri logda self-test başlangıcı vardır, başarı satırı yoktur. Kanıtlar [`network-qemu-20261210-164921.log`](network-qemu-20261210-164921.log), [PCAP](network-qemu-20261210-164921.pcap) ve [JSON](network-qemu-20261210-164921.json) dosyalarıdır.

Paket PCAP'i ağ frame'lerinin uçtan uca gittiğini gösterir; kernel callback başarı logunun yerine geçmez. Scheduler context-materialization denemesi QEMU Bash testinde fatal page fault ürettiği için geri alındı. Geri alma sonrası da `0x202` instruction-pointer fault'u tekrarlandı. Bu sonuç kök nedeni tek başına belirlemez. Güncel host/QEMU regresyon özeti [`network-regression-20261210-1957-final.log`](network-regression-20261210-1957-final.log) dosyasındadır.

Socket syscall ABI'si, kernel DNS/TCP API kullanımı, HTTP/curl, TLS, IRQ/MSI ve gerçek RTL8168B cihaz testi bu aşamada eklenmedi. Ağ tasarım sözleşmesi [`net-stack-design.md`](net-stack-design.md) içindedir.
