# NPKernel Aşama 1.1 raporu: e1000 → netdev → lwIP worker

**Tarih:** 10 Aralık 2026  
**Durum:** FAIL / PASS değil. Strict shell-açık `make test-net-qemu` kabul zinciri tamamlanmadı; DNS/Aşama 1.2 başlatılmadı.

## Değişenler

- `src/drivers/e1000.c`, doğrudan PCI tarama yerine Device Manager `devmgr_register_driver` kaydı ve eşleşen BDF üzerinden probe kullanacak şekilde taşındı.
- `src/net/netstack.c` içine bounded worker aşama/heartbeat ve lwIP RX işaretleri eklendi. Raw ICMP callback eşleşen Echo Reply için `ping_success` kaydı üretir ve işlenmiş paket için `0` döndürür.
- `arch/x86_64/entry.asm` içindeki `context_save` dışa aktarıldı. `src/proc/process.c` ring-0 → ring-3 handoff’unda kernel worker continuation’ını saklama/geri yükleme denemesi ve sınırlı scheduler izleri içeriyor.
- `src/arch/irq.c` için interrupt-frame restore denemesi erken `#GP` verdiği için geri alındı. Kaynakta `restore_kernel_frame` yolu korunuyor; continuation’ın scheduler yield sonrası ilerlemesi henüz kanıtlanmadı.
- Kullanıcının dört kararı `agent.md` ve `docs/net-stack-design.md` içine kaydedildi. lwIP invariant assert politikası da kararla eşitlendi. `third_party/lwip` değiştirilmedi ve özel ARP/IPv4/ICMP yığını yazılmadı.
- TODO’da Aşama 1.1 tamamlanmamış olarak işaretlendi; Aşama 1.2’nin strict QEMU PASS önkoşulu eklendi.
- Önceden doğrulanmış değişiklik öncesi yedek: `/home/ubuntu/npkernel-backup-stage1.1-prepass-20261210-172132.tar.gz`.

## Geçen ve kalan testler

| Etiket | Test | Sonuç |
|---|---|---|
| [HOST] | `make clean && make -j2 all && make check` | Geçti. |
| [HOST] | `make test-netdev` | 59 kontrol geçti. |
| [HOST] | `make test-device-manager` | 12/12 geçti. |
| [HOST] | Son varsayılan build sonrası `make check && make test-netdev test-device-manager` | Geçti; 59 netdev kontrolü ve Device Manager 12/12. Kayıt: `network-stage1.1-final-host-tests.log`. |
| [QEMU] | `make test-net-qemu` strict, shell açık | FAIL. DORA PCAP’te görülüyor; DHCP bound, gateway ARP reply, ICMP roundtrip, `ping_success` ve sayısal RX/TX sayaç kabulü tamamlanmadı. Run 5 ham hedef kaydı `network-stage1.1-strict-qemu-run-5.log`; PCAP/JSON/seri dosyaları `network-qemu-20261210-174308.{pcap,json,log}`. |
| [QEMU] | Son kaynakla strict `make test-net-qemu` | FAIL, exit 2. JSON `dhcp_dora=true`; gateway ARP request/reply, ICMP roundtrip, DHCP bound, `ping_success` ve sayaçlar false/null. Kanıt: `network-stage1.1-final-strict-qemu-run.log`, `network-qemu-20261210-175349.{log,pcap,json}`. |
| [QEMU] | Geçici `restore_interrupt_frame` denemesi | FAIL; `network-qemu-20261210-174605.log` erken `#GP` gösteriyor. Bu değişiklik geri alındı ve mevcut kaynakta yok. |
| [HOST] | Varsayılan `NPK_NET_BOOT_SELFTEST=0` build | Strict hedef hata ile sonlandığından ayrıca `make clean && make -j2 all` çalıştırıldı; başarılı oldu. Son kayıt: `network-stage1.1-final-default-build.log`. |
| [DONANIM] | Fiziksel e1000/RTL8168B/RTL8111B | Test yapılmadı. |

Strict denemelerde bounded trace worker’ın ilk lwIP poll’unu tamamlayıp `timer_sleep_ticks` dönüşünden sonra `scheduler_yield` öncesine geldiğini gösteriyor. Sonrasında continuation yeniden başlamıyor. Bu, DHCP bound/ARP/ping eksikliğinin gözlenen scheduler bağlantısıdır; frame/restore ABI uyuşmazlığının kesin kök neden olduğu henüz kanıtlanmadı.

## Henüz yapılmayanlar

- Strict kapının istediği DHCP bind, gateway ARP request/reply, ICMP echo request/reply, `ping_success` ve pozitif RX/TX sayacı zincirini geçirmek.
- Fiziksel NIC doğrulaması, DNS/Aşama 1.2, TCP/socket ABI ve ağ dalını ana ağa birleştirmek. Ana ağ birleştirmesi kullanıcı kararı gereği Aşama 1.4 sonrasıdır.

## En küçük sonraki adım

Strict QEMU denemesi ve temiz `NPK_NET_BOOT_SELFTEST=0` build tamamlandı. Bir sonraki küçük iş, continuation’ın yield sonrasında neden dönmediğini frame/restore ABI’si üzerinden izole eden dar kapsamlı test/düzeltme yapıp aynı strict gate’i tekrarlamaktır. Kabul şartları geçene kadar Aşama 1.1 FAIL ve DNS kapalı kalır.
