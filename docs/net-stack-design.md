# NPKernel ağ yığını tasarımı — Aşama 1.4

**Güncelleme:** 10 Aralık 2026

## Kullanıcı tarafından onaylanan mimari kararlar

1. Gelecekteki çekirdek socket katmanı lwIP `NO_SYS=1` raw API üzerinde kurulacak; lwIP'e tek ağ-worker'ı sahip olacak.
2. e1000, `ahci.c` örüntüsündeki `devmgr_register_driver` eşleştirme ve bounded probe yapısına taşınacak.
3. lwIP iç invariant ihlalleri panic olarak kalacak. Güvenilmeyen ağ girdisinin erişebildiği hatalı durumlar kontrollü paket düşürme ve sayaç artırma ile ele alınacak.
4. Ağ dalı ana ağa Aşama 1.4 (Socket API) tamamlandıktan sonra birleştirilecek.

Bu kararlar kapsam yönüdür; Aşama 1.1'in tüm kabul kapıları PASS olduktan sonra Aşama 1.2 DNS çözümlemesi eklendi. Güncel QEMU kanıtı `verification.md` içindedir.

## Katmanlar ve veri yolu

```text
QEMU 82540EM / Intel e1000 (polling DMA)
                    │ Ethernet frame
                    ▼
      netdev (cihaz kaydı, MTU/bounds, sayaçlar)
                    │ RX callback / TX callback
                    ▼
 lwIP 2.1.3 (NO_SYS=1, Ethernet/ARP/IPv4/ICMP/UDP/TCP/DHCP/DNS)
                    ▲
                    │ yalnızca ağ worker'ı
                    ▼
 netstack worker: netdev_poll_all → netstack_poll → sleep 1 tick → yield
```

RTL8168B/RTL8111B için XID `0x380` whitelist sürücüsü de `netdev` arayüzünü kullanır; gerçek cihazda paket I/O doğrulaması yapılmadı. Boot sırası, `netdev_init` ve e1000 kaydından sonra ağ worker'ını başlatır. Ağ polling'i ISR içinde çalışmaz. Worker zamanlayıcı tick'i başına bir kez polling yapar; bu IRQ/MSI veya ayrı bir boşta polling döngüsü değildir.

## Sabit sınırlar

| Kaynak | Sınır |
|---|---:|
| Kayıtlı netdev | En çok 8 |
| Ethernet frame | En çok 1518 byte |
| MTU | 1500 byte |
| e1000 RX/TX descriptor halkası | 16 / 16 descriptor |
| e1000 RX tamponu | 2048 byte |
| lwIP heap (`MEM_SIZE`) | 64 KiB |
| lwIP pbuf pool | 24 × 1600 byte |
| lwIP pbuf / raw PCB / UDP PCB | 24 / 4 / 8 |
| lwIP TCP PCB / listen PCB / TCP segment | 8 / 4 / 32 |
| lwIP timeout kaydı | 16 |

RX callback Ethernet başlığı için minimum uzunluğu, netdev frame üst sınırını, e1000 descriptor length/error alanlarını ve pbuf tahsisini sınar. lwIP'e verilen `pbuf` uzunluğu frame uzunluğuna eşittir. TX tarafı pbuf toplam boyutunu 14…1518 byte aralığında sınar ve kopyalanan byte sayısını doğrular. Kısa/bozuk frame lwIP'e verilmez veya lwIP tarafından reddedilince düşürülüp sayaçlanır; heap/pbuf tükenmesi panic yerine drop/hata yoludur.

## Eşzamanlılık ve snapshot

`NO_SYS=1`, `SYS_LIGHTWEIGHT_PROT=0` ve `LWIP_TCPIP_CORE_LOCKING=0` kullanılır. lwIP arayüzleri, raw PCB, DHCP/DNS durumu ve ağ sayaçları üzerinde işlemi yalnız ağ worker'ı yürütür. ISR ağ yapılarına dokunmaz; sürücü polling'i worker bağlamında yapılır. DNS API yalnız worker bağlamında `dns_gethostbyname()` çağırır. Bounded bekleme sırasında her turda `netdev_poll_all()` ve `netstack_poll()` çağrılır; worker lwIP sahipliğini bırakmaz. Status snapshot aynı kilitle serialize edilir.

`/proc/netinfo` okuyucusu lwIP yapılarından doğrudan alan çekmez. Ağ worker'ı ve status okuyucusu `netstack_lock` ile serialize edilir; kilit worker'ın `netdev_poll_all` ve `netstack_poll` çağrılarının çevresinde alınır. Proc snapshot, bu kilidi alıp gerekli alanları kopyaladıktan sonra bırakır. Kilit sırası tek yönlüdür: `netstack_lock` dışta, altındaki lwIP/netdev erişimi içte; netdev veya lwIP callback'i bu kilidi yeniden almamalıdır. E1000 ISR yoktur. Ping, DNS ve TCP probe'un bounded bekleme adımları her turda polling yapar ve `scheduler_yield()` çağırmaz; tick beklerken aynı worker continuation'ı ve lwIP sahipliği korunur. Snapshot okuyucusu bu sınırlı bekleme tamamlanana kadar kilidi alamaz. Scheduler henüz SMP'de iş yükü dağıtmaz; bu kilit BSP üzerindeki thread yarışmasını kapatır, genel SMP-safe kernel garantisi vermez.

## Byte order ve checksum

IPv4 adresleri loglanırken noktalı-dörtlü byte dizisi kullanılır; `ip4_addr_t.addr` ham tamsayı olarak yazdırılmaz. Ethernet, IPv4, UDP ve ICMP wire alanları ağ sırasındadır. Ping self-test, hedef IP'yi dört byte olarak alır; `inet_chksum()` sonucu lwIP/x86 little-endian yerleşimiyle ICMP checksum byte alanına kopyalanır. PCAP doğrulayıcı Ethernet/IP/UDP/ICMP alanlarını `struct` ağ sırası formatlarıyla (`!`) okur ve checksum'u packet byte'ları üzerinden denetler.

## DHCP, ping ve hata ayrımı

DHCP dinamiktir; statik IP fallback yoktur. IP, maske ve gateway ayrı insan-okunur log satırlarıyla raporlanır. DHCP option 6, lwIP'in `dns_setserver()` yoluyla DNS tablosuna aktarılır. `NPK_NET_BOOT_SELFTEST=0` varsayılandır. Self-test açıldığında worker, DHCP binding sonrası gateway'e ICMP echo gönderir; ping başarılıysa lwIP DNS API ile `example.com` çözer ve çözümlenen IPv4'e TCP/80 üzerinden sabit bir HTTP/1.0 GET yollar. DNS hostname/timeout sınırlandırılmıştır. Link-down, boş/geçersiz hostname, DNS sunucusu yok, lookup failure ve timeout ayrı DNS hata kodlarıdır. DNS callback yalnız worker poll'u sırasında işlenir.

## Bounded raw TCP/HTTP probe

`netstack_tcp_http_probe()` tek-worker lwIP raw API'sinde TCP PCB oluşturur, bağlantı açar ve sabit `GET / HTTP/1.0` isteğini kopyalanmış TX tamponundan yazar. RX verisi en çok 1024 byte ve status line en çok 128 byte tutulur. Callback'ler bağlantı, veri, FIN/RST ve async hata durumlarını worker poll'u içinde işler. Probe timeout'u en çok 1000 tick'tir; her bekleme turunda `netdev_poll_all()` ve `netstack_poll()` çalışır. Başarı, yalnızca yanıtın ilk HTTP status line'ı doğrulandıktan sonra `tcp_http_success` ile raporlanır. Normal bitiş `tcp_close()` ile temizlenir; bağlantı kurulamayan veya abort gereken yol kendi PCB sahipliğini bırakır. Link-down, timeout, TCP/RST, HTTP cevap ve kaynak hataları farklı API sonuç kodlarıdır.

## Güven sınırı ve lwIP assert politikası

NIC frame'leri güvenilmeyen girdidir. Protokol başlıklarının parse edilmesi lwIP'e bırakılır; yerel glue kodu offset/length doğrulamasını yapar ve unaligned alanları byte kopyasıyla taşır. Host/QEMU testleri checksum ve paket dizilerini kontrol eder. Kullanıcı kararı gereği gerçek lwIP iç invariant ihlalleri panic olarak kalır. Güvenilmeyen ağ girdisinin erişebildiği hatalı durumlar giriş doğrulamasıyla drop edilir ve uygun sayaç artırılır. `third_party/lwip` değiştirilmez.

## Aşama 1.4: sınırlı IPv4 TCP/UDP socket ABI

Kullanıcı alanı için Linux x86_64 syscall numaraları `socket` 41, `connect` 42, `sendto` 44 ve `recvfrom` 45 olarak kullanılır. ABI, IPv4 `sockaddr_in` ile TCP stream ve UDP datagram istemci kullanımını hedefler. AF_UNIX/IPv6, listen/accept, server API'si, socket option'larının genel kümesi ve tam Linux flag/nonblocking semantiği kapsam dışıdır. Desteklenmeyen aile `-EAFNOSUPPORT`, desteklenmeyen protocol/type bileşimi `-EPROTONOSUPPORT` ile reddedilir.

Socket'ler ayrı bir descriptor türü namespace'i değil, ortak VFS open-handle/refcount modelinin nesneleridir. `dup`/`dup2`/`fcntl` duplicate'ları ve fork/transfer ile tutulan descriptor'lar aynı açık description, socket durumu ve receive kuyruğunu paylaşır. Her descriptor kapanışı bir referans düşürür; son referans kapandığında PCB/buffer kaynakları serbest bırakılır. Sistem genelinde en çok 16 socket slotu bulunur; her socket için sabit RX/TX ring buffer ve socket state lock kullanılır. Kullanıcı uzunlukları ve kopyalar bounded olup overflow denetiminden geçer.

`NO_SYS=1` lwIP raw API sahipliği tek ağ-worker'ındadır. Syscall thread'i lwIP PCB'sine doğrudan dokunmaz: syscall girdilerini doğrular, gereken adres/veriyi kernel-owned bounded tamponuna `copyin` eder, worker'a iş emri verir ve worker lwIP callback/poll akışında işi yürütür. Çıktı worker sonucundan bounded kernel buffer'a alınır; `recvfrom` payload/adres/uzunluk `copyout` işleminden önce kullanıcı aralığı doğrulanır. Kullanıcı pointer'ı lwIP'e veya callback state'ine asla geçirilmez. Hatalı pointer `-EFAULT`; lwIP/socket kaynak veya state hataları uygun negatif errno/sonuç koduna çevrilir.

`user/libc` için `socket()`, `connect()`, `send()`/`sendto()` ve `recv()`/`recvfrom()` wrapper'ları syscall numaraları ve Linux AMD64 register dizilimini kullanır; negatif kernel errno'yu `-1` ve `errno` olarak dönüştürür. Bloklayan read/receive, veri gelene kadar yield/sleep ile bekler; `O_NONBLOCK` socket veri yokken `-EAGAIN` döndürür. `poll`/`epoll` socket readiness dalları VFS üzerinden socket state'e bağlanır. Bu, genel amaçlı libc değil, sınırlı freestanding runtime arayüzüdür. Ring-3 HTTP probe'u userspace wrapper + socket syscall + worker + lwIP yolunu strict QEMU kapısında doğruladı; kanıt [`verification.md`](verification.md) içindedir.

## Açık sınırlar

Aşama 1.4 bounded userspace IPv4 TCP/UDP socket API'sidir; genel HTTP istemcisi, TLS veya IRQ/MSI eklemez. Ring-3 HTTP testinde `socket` → `connect` → `write` → `read` yolu ile HTTP 200 userspace'e kopyalandı; UDP DNS query-response da PCAP'te doğrulandı. Negatif ABI sınırları ve socket-slot exhaustion için ayrı runtime testleri bu gate kapsamında değildir. e1000, PCI Device Manager sürücü kaydı ve BDF tabanlı bounded probe üzerinden kaydedilir. Fiziksel NIC uyumluluğu doğrulanmamıştır. Güncel test sonuçları [`verification.md`](verification.md) içindedir.
