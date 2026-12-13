

## Güncel scheduler yield düzeltmesi — 2026-12-10

1. **Değişenler:** `arch/x86_64/entry.asm` içindeki `context_restore` ve `context_switch`, saved RIP'e doğrudan atlayıp saved RSP'yi post-call konumuna getiriyor. Böylece askıda kalan continuation'ın return-address slot'una bağımlılık kaldırıldı. `src/proc/process.c`'de yalnızca bir kez yazılan saved user-frame CS teşhis kaydı eklendi. Ağ kaynaklarına dokunulmadı.
2. **Geçenler:** `make clean && make -j2 all && make check`, `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` geçti. Kanıtlar `docs/yield-context-clean-build-check.log`, `docs/yield-context-bash-qemu.log`, `docs/yield-context-usb-qemu.log` ve `docs/yield-context-ahci-qemu.log` içindedir.
3. **Kalan test:** `make test-net-qemu` başarısız oldu. PCAP DHCP DORA'yı içeriyor; DHCP bound, gateway ARP/ICMP, `ping_success` ve pozitif RX/TX sayaçları yok. Son teşhis kaydı seçilen user CS değerinin `0x23` olduğunu doğruladı, ancak worker continuation'ı yeniden çalışmadı. Aşama 1.1 PASS değildir; DNS/Aşama 1.2'ye geçilmeyecek.
4. **Ağ kanıtı:** Son çalışma `docs/network-qemu-20261210-183748.log`, `.pcap` ve `.json`; komut çıktısı `docs/yield-context-net-qemu-csdiag.log` içindedir. İlk test matrisi durumları `docs/yield-context-regression-status.txt` içindedir.
5. **Varsayılan derleme:** Ağ test hedefi sonrasında `NPK_NET_BOOT_SELFTEST=0` ile clean rebuild tamamlandı. Aynı varsayılan yapılandırma ilk matriste `make clean && make -j2 all && make check` ile de geçti.
6. **Yedek:** Görev öncesi doğrulanmış arşiv `/home/ubuntu/npkernel-backup-yield-fix-20261210-181144.tar.gz`.
7. **Henüz yapılmayanlar:** Strict ağ gate'i PASS değil; fiziksel NIC testi yapılmadı.
8. **En küçük sonraki adım:** Scheduler yield/IRQ izine seçilen thread'in durumunu, saved frame türünü, RIP ve RSP'yi tek seferlik bounded kayıt olarak ekleyip worker'ın neden tekrar seçilmediğini belirle; sonra yalnız scheduler/assembly yolunu düzeltip tüm regresyon matrisini yeniden çalıştır.


## Scheduler worker-selection follow-up — 2026-12-10

1. **Değişiklik:** `scheduler_preempt()` içindeki deneysel Ring-3 syscall continuation `context_save()` yolu kaldırıldı. `timer_sleep_ticks()` artık bekleme sırasında scheduler’ın pending durumunu kontrol edip güvenli kernel çağrı sınırında `scheduler_yield()` çağırıyor. Ring-3 syscall continuation’ı Ring-0 veya başka Ring-3 thread’e gönüllü yield ederken `context_switch`/`context_save` ile saklanıyor; Ring-3 kesme frame’i ise mevcut `iretq` restore yolunda tutuluyor.
2. **Teşhis:** Önceki deneysel kesme yolu Bash/AHCI testlerinde `0x81` adresli page fault üretti. `0xffffffff8003a0d7` adresi `irq_timer_stub` içinde timer dispatcher dönüş frame’ini okuyan komuttu. Güvenli yield sınırına taşındıktan sonra Bash, user-to-user yield’deki eksik continuation kaydı düzeltilince geçti.
3. **Build/check:** `make clean && make -j2 all && make check` geçti (`docs/worker-selection-final-20261210-build-check.log`).
4. **Regresyonlar:** `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` geçti; sonuçlar `docs/worker-selection-final-20261210-bash-qemu.log`, `...-usb-qemu.log` ve `...-ahci-qemu.log`.
5. **Net gate:** `make test-net-qemu` başarısız (`docs/worker-selection-final-20261210-net-qemu.log`). Seri log DHCP bound ve gateway ARP/ICMP self-test başlangıcını gösteriyor; fakat `gateway ICMP echo timed out` görülüyor ve `ping_success` yok. PCAP’te gateway ARP request/reply ile geçerli ICMP Echo request/reply mevcut. Strict gate `ping_success_log=false` nedeniyle PASS değil. Kanıt: `docs/network-qemu-20261210-190513.log`, `.pcap` ve `.json`.
6. **Varsayılan derleme:** Testlerden sonra `make clean && NPK_NET_BOOT_SELFTEST=0 make -j2 all && NPK_NET_BOOT_SELFTEST=0 make check` geçti (`docs/worker-selection-final-20261210-default-build.log`).
7. **Toplu durum:** `docs/worker-selection-final-20261210.status` içinde tüm exit kodları kayıtlıdır: build/check 0, Bash 0, USB 0, AHCI 0, net 2, varsayılan build/check 0.
8. **Kapsam ve yedek:** Bu turda yalnız `src/proc/process.c` ve `src/arch/timer.c` değiştirildi; `src/net/` ve `src/drivers/e1000.c` değiştirilmedi. Önceki onaylı yedek: `/home/ubuntu/npkernel-backup-worker-selection-20261210-184338.tar.gz`.
9. **Sonuç ve sonraki adım:** Scheduler değişiklikleri build ve Bash/USB/AHCI regresyonlarından geçti. Aşama 1.1 strict PASS değildir; sonraki en küçük adım, worker’ın Echo Reply sonrasında yeniden çalışıp raw ICMP callback’i işleyememesini scheduler/worker heartbeat’iyle izlemek ve `ping_success` oluşmadan PASS bildirmemektir.


## Aşama 1.1 ICMP callback kapanışı — 2026-12-10

1. **Yedek:** Görev öncesi `/home/ubuntu/npkernel` arşivlendi ve tar listelemesiyle doğrulandı: `/home/ubuntu/npkernel-backup-netstack-ping-20261210-2211.tar.gz`.
2. **Kök neden:** `ping_receive()` paketin ilk baytlarını ICMP başlığı sanıyordu. Gerçek raw callback pbuf’ı IPv4 başlığıyla başlıyordu (`0x45 0x00`); bu nedenle callback Echo Reply türü, identifier ve sequence alanlarını yanlış offset’ten okuyordu.
3. **Düzeltme:** Yalnız `src/net/netstack.c` değiştirildi. Callback artık IPv4 sürümünü/IHL’yi okuyup ICMP başlığını doğru offset’ten kopyalıyor. `netstack_ping_once()` beklerken her turda `netdev_poll_all()` ve `netstack_poll()` çağırıyor; eşleşen Echo Reply’de bayrak set edilip döngü erken sonlanıyor. Başarı yolunda `ping_success` ve RX/TX sayaçları yazdırılıyor.
4. **Build/check:** `make clean && make -j2 all && make check` geçti; sonuç `docs/netstack-ping-final-20261210-build-check.log` içinde.
5. **Aşama 1.1 ağ testi:** `make test-net-qemu` geçti. Test raporundaki DHCP DORA, gateway ARP request/reply, ICMP roundtrip, DHCP bound log, `ping_success_log` ve `rx_tx_counters_nonzero` kontrollerinin tümü `true`. Seri logda `ping_success: ICMP Echo Reply matched`, `gateway ARP+ICMP echo succeeded`, RX=4 ve TX=8 görüldü. Kanıt: `docs/netstack-ping-final-20261210-net-qemu.log`, `docs/network-qemu-20261210-191837.log`, `.pcap` ve `.json`.
6. **Regresyonlar:** `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` geçti. Kayıtlar `docs/netstack-ping-final-20261210-bash-qemu.log`, `...-usb-qemu.log` ve `...-ahci-qemu.log` içinde.
7. **Varsayılan build:** Testlerden sonra `make clean && NPK_NET_BOOT_SELFTEST=0 make -j2 all && NPK_NET_BOOT_SELFTEST=0 make check` geçti (`docs/netstack-ping-final-20261210-default-build.log`).
8. **Kapsam:** Bu mikro-görevde yalnız `src/net/netstack.c` değiştirildi. Scheduler ve sürücü dosyalarına dokunulmadı. Tüm exit kodları `docs/netstack-ping-final-20261210.status` içinde 0.
9. **Kapanış:** Aşama 1.1 strict QEMU gate’i PASS. DHCP bound → gateway ARP → ICMP Echo Request/Reply → `ping_success` ve pozitif RX/TX sayaçları doğrulandı.

## Aşama 1.2 — kernel-içi UDP/DNS çözümleme — 2026-12-10

1. **Yedek:** Değişiklik öncesi `/home/ubuntu/npkernel` arşivlendi; 1.073 girişlik tar listelemesi doğrulandı: `/home/ubuntu/npkernel-backup-stage1.1-before-dns-20261210-2229.tar.gz`.
2. **DNS API:** `netstack_dns_resolve()` lwIP `dns_gethostbyname()` kullanır. Hostname uzunluğu 253 byte, DNS query bekleme süresi en çok 300 tick ile sınırlıdır. Bekleme turu `netdev_poll_all()` ve `netstack_poll()` çağırır; lwIP erişimi ağ worker'ında kalır. Hata kodları boş/geçersiz girdi, link-down, DNS sunucusu yok, lookup failure, timeout ve eşzamanlı istek için ayrıdır.
3. **DHCP DNS doğrulaması:** lwIP DHCP option 6'yı `dns_setserver()` ile DNS tablosuna atar. Boot self-test `dns_getserver(0)` sonucunun `10.0.2.3` olduğunu doğrular ve seri loga yazar.
4. **Boot self-test:** Yalnızca gateway ICMP ping başarılı olduktan sonra `example.com` çözülür. Seri kanıt: `dns_success: example.com=104.20.23.154`.
5. **Strict ağ kapısı:** `make test-net-qemu` `[QEMU] PASS` verdi. DHCP DORA/ACK option 6, gateway ARP ve ICMP round-trip, `ping_success`, pozitif RX/TX sayaçları, lwIP DNS tablosundaki `10.0.2.3`, UDP/53 query-response transaction eşleşmesi ve dotted-quad DNS sonucu geçti. Kanıtlar [`netstack-dns-net-qemu.log`](docs/netstack-dns-net-qemu.log), [serial](docs/network-qemu-20261210-193658.log), [PCAP](docs/network-qemu-20261210-193658.pcap) ve [JSON](docs/network-qemu-20261210-193658.json).
6. **Regresyonlar:** `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` exit 0 ile geçti: [`Bash`](docs/netstack-dns-test-bash-qemu.log), [`USB`](docs/netstack-dns-test-usb-qemu.log), [`AHCI`](docs/netstack-dns-test-ahci-qemu.log).
7. **Build/check:** İlk `make clean && make -j2 all && make check` geçti. Tüm QEMU testlerinden sonra `NPK_NET_BOOT_SELFTEST=0` ile clean build ve `make check` tekrar geçti: [`netstack-dns-default-build.log`](docs/netstack-dns-default-build.log).
8. **Kapsam:** DNS API ve self-test `src/net/netstack.c`, public declaration `include/npk/netstack.h`, QEMU PCAP/serial gate `tests/qemu_net_smoke.py` içinde. lwIP third-party kodu, scheduler ve sürücüler değiştirilmedi. DNS ayarının DHCP option 6 ile zaten türetildiği için `lwipopts.h` değiştirilmedi. Fiziksel NIC testi yapılmadı.
9. **Sonuç:** Aşama 1.2 bounded DNS strict QEMU gate'i **PASS**. Önceki Aşama 1.1 kabul kapıları da DNS genişletmesiyle birlikte tekrar doğrulandı.


## Aşama 1.3 kernel-içi TCP/HTTP — 2026-12-10

1. **Yedek:** Değişiklik öncesi Aşama 1.2 dizini `/home/ubuntu/npkernel-backup-stage1.2-before-tcp-20261210-2250.tar.gz` olarak arşivlendi ve 1.082 girişle doğrulandı.
2. **TCP API:** `netstack_tcp_http_probe()` lwIP raw TCP API'sini kullanır. RX sınırı 1024 byte, HTTP status-line sınırı 128 byte ve timeout üst sınırı 1000 tick'tir. Bekleme döngüsünün her adımı `netdev_poll_all()` ve `netstack_poll()` çağırır. Bağlantı/RST, link-down, timeout, HTTP response ve kaynak hataları ayrı sonuç kodlarına ayrılmıştır; normal kapanış `tcp_close()` kullanır.
3. **Boot self-test:** `NPK_NET_BOOT_SELFTEST=1` iken gateway ping ve `example.com` DNS başarılı olduktan sonra çözümlenen IP'nin TCP/80 portuna `GET / HTTP/1.0` isteği gönderilir. Seri çıktı `tcp_http_success: HTTP/1.1 200 OK` oldu.
4. **Strict ağ gate'i:** `make test-net-qemu` `[QEMU] PASS` verdi. DHCP, ARP/ICMP, DNS, TCP SYN/SYN-ACK/final ACK, GET payload, HTTP yanıt payload'ı, DNS hedef IP eşleşmesi ve serial status-line eşleşmesi geçti. Kanıtlar [`netstack-tcp-net-qemu.log`](docs/netstack-tcp-net-qemu.log), [serial](docs/network-qemu-20261210-195740.log), [PCAP](docs/network-qemu-20261210-195740.pcap) ve [JSON](docs/network-qemu-20261210-195740.json).
5. **İlk build/check:** `make clean && make -j2 all && make check` geçti: [`netstack-tcp-build-check.log`](docs/netstack-tcp-build-check.log).
6. **Regresyonlar:** `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` exit 0: [`Bash`](docs/netstack-tcp-test-bash-qemu.log), [`USB`](docs/netstack-tcp-test-usb-qemu.log), [`AHCI`](docs/netstack-tcp-test-ahci-qemu.log).
7. **Son varsayılan build/check:** Testlerden sonra `make clean && NPK_NET_BOOT_SELFTEST=0 make -j2 all && NPK_NET_BOOT_SELFTEST=0 make check` geçti: [`build`](docs/netstack-tcp-default-build.log), [`check`](docs/netstack-tcp-default-check.log). Makefile varsayılanı `NPK_NET_BOOT_SELFTEST=0` olarak kaldı.
8. **Kapsam ve donanım:** `include/npk/netstack.h`, `src/net/netstack.c`, `tests/qemu_net_smoke.py`, `docs/net-stack-design.md`, `docs/verification.md` ve bu rapor güncellendi. lwIP third-party kodu değiştirilmedi. Fiziksel NIC testi yapılmadı.
9. **Sonuç:** Aşama 1.3 bounded kernel-içi TCP/HTTP probe'u strict QEMU gate'i ve Bash/USB/AHCI regresyonlarıyla **PASS**. Sonraki planlı aşama 1.4 Socket API'dir; ağ dalı o aşama tamamlanana kadar ana ağa birleştirilmeyecek.


## Aşama 1.4 — Ring-3 IPv4 TCP/UDP socket alt kümesi — 2026-12-10

1. **Yedek:** Aşama 1.3 kaynak ağacı önceden arşivlenmiş ve doğrulanmıştır: `/home/ubuntu/npkernel-backup-stage1.3-before-socket-20261210-2313.tar.gz`.
2. **Socket/VFS:** En çok 16 bounded slot, sabit RX/TX ring buffer ve durum kilidi eklendi. Socket FD'leri VFS `read`/`write`/`close` ve poll/epoll readiness yollarına bağlandı; ortak open-handle refcount modeli korunur. lwIP PCB/callback erişimi tek ağ-worker'ında kalır. Blocking read/receive güvenli yield/sleep ile bekler.
3. **Syscall ve userspace ABI:** `socket` 41, `connect` 42, `sendto` 44 ve `recvfrom` 45 uygulanmıştır; kullanıcı adresleri/tamponları `copyin`/`copyout` ile işlenir. IPv4 TCP/UDP ve minimal DNS `gethostbyname` yolu vardır. `setsockopt`/`getsockopt` güvenli `-ENOPROTOOPT` stub'larıdır. Tam Linux/POSIX socket uyumluluğu iddia edilmez.
4. **Strict Ring-3 QEMU:** `make test-net-qemu` `[QEMU] PASS`, exit 0 verdi; rapordaki 25/25 kontrol geçti. Ring-3 `socket` → `connect` → `write` → `read` HTTP işlemi `HTTP/1.1 200 OK` yanıtını userspace'e kopyaladı ve process status `0` ile çıktı. UDP DNS transaction'ı da PCAP'te eşleşti. [`stage1.4-net-qemu.log`](docs/stage1.4-net-qemu.log), [serial](docs/network-qemu-20261210-203955.log), [PCAP](docs/network-qemu-20261210-203955.pcap), [JSON](docs/network-qemu-20261210-203955.json).
5. **Temiz build/check:** `make clean && make -j2 all && make check` exit 0: [`stage1.4-clean-build-check.log`](docs/stage1.4-clean-build-check.log).
6. **Regresyonlar:** `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` ayrı ayrı exit 0: [`Bash`](docs/stage1.4-bash-qemu.log), [`USB`](docs/stage1.4-usb-qemu.log), [`AHCI`](docs/stage1.4-ahci-qemu.log).
7. **Son varsayılan derleme:** Testlerden sonra `make clean && NPK_NET_BOOT_SELFTEST=0 make -j2 all && NPK_NET_BOOT_SELFTEST=0 make check` exit 0: [`stage1.4-default-clean-build-check.log`](docs/stage1.4-default-clean-build-check.log). Makefile varsayılanı `NPK_NET_BOOT_SELFTEST=0` olarak bırakıldı; toplu exit kodları [`stage1.4-status.txt`](docs/stage1.4-status.txt) içinde 0'dır.
8. **Belgeler/kapsam:** `docs/user-abi.md`, `docs/syscalls.md`, `docs/net-stack-design.md`, `docs/verification.md` ve bu rapor güncellendi. Negatif family/protocol, hatalı user pointer ve 16-slot exhaustion için ayrı QEMU senaryoları koşulmadı; fiziksel NIC testi yapılmadı. Workspace Git checkout'u değildir (`.git` yok), bu nedenle ağ dalını ana ağa merge etme işlemi uygulanamadı.
9. **Sonuç:** Aşama 1.4'ün istenen Ring-3 TCP HTTP uçtan uca kapısı ve UDP DNS yolu strict QEMU kanıtıyla **PASS**; temiz build/check, Bash, USB ve AHCI regresyonlarının tümü exit 0'dır. Tam Linux socket ABI veya ayrı test edilmemiş hata sınırları için PASS iddiası yoktur.

## Aşama 1.5 — Ring-3 Bash `curl.elf` / açık HTTP kapanışı — 2026-12-11

1. **Yedek:** Değişiklik öncesi çalışan Aşama 1.4 kaynak ağacı `/home/ubuntu/npkernel-backup-stage1.4-before-curl-20261210-211050.tar.gz` olarak alındı; gzip/tar bütünlüğü ve 870 arşiv girdisi doğrulandı.
2. **Uygulama:** `user/curl.c` ve `user/curl_start.asm` eklendi; Makefile ve `tools/make_initramfs.py` `/bin/curl.elf` dosyasını üretip paketliyor. Bash'in mevcut dış ELF çözümleme yolu `curl http://example.com/` komutunu başlatıyor. URL host/path/port sınırları, port taşma kontrolü, CR/LF reddi ve sabit request/response buffer'ları uygulanmıştır.
3. **HTTP/soket davranışı:** DNS → IPv4 TCP socket → connect → tam send döngüsü → 2 KiB recv parçalarıyla en çok 16 KiB yanıt → doğrulanan HTTP/1.0/1.1 status/header → stdout tam-yazım döngüsü → close uygulanır. HTTPS/TLS ve desteklenmeyen şemalar hata mesajı ve nonzero çıkışla reddedilir; tüm hata yollarında açılmış socket kapatılır.
4. **Build/check:** Final kaynakla `make clean && NPK_NET_BOOT_SELFTEST=0 make -j2 all && NPK_NET_BOOT_SELFTEST=0 make check` exit 0; kayıt [`docs/stage1.5-clean-build-check.log`](docs/stage1.5-clean-build-check.log). Testlerden sonra varsayılan yapılandırma aynı clean build/check ile tekrar kuruldu ve exit 0 verdi: [`docs/stage1.5-default-clean-build-check.log`](docs/stage1.5-default-clean-build-check.log). Makefile varsayılan `NPK_NET_BOOT_SELFTEST=0` korunmuştur.
5. **Bash HTTP pozitif/HTTPS negatif QEMU:** `make test-bash-qemu` exit 0. Shell üzerinden HTTP gerçek `Example Domain` gövdesini stdout'a yazdı; hemen sonraki HTTPS çalıştırması child exit status 1 ile sonlandı. Test `[QEMU] PASS` verdi: [`docs/stage1.5-test-bash-qemu.log`](docs/stage1.5-test-bash-qemu.log).
6. **Regresyonlar ve strict ağ:** `make test-usb-qemu`, `make test-ahci-qemu` ve `make test-net-qemu` exit 0. Strict ağ testi DHCP, ARP/ICMP, UDP/53 DNS, TCP üçlü el sıkışma ve HTTP request/response için `[QEMU] PASS` verdi (40 frame): [`docs/stage1.5-test-net-qemu.log`](docs/stage1.5-test-net-qemu.log), seri [`network-qemu-20261210-213416.log`](docs/network-qemu-20261210-213416.log), PCAP [`network-qemu-20261210-213416.pcap`](docs/network-qemu-20261210-213416.pcap), JSON [`network-qemu-20261210-213416.json`](docs/network-qemu-20261210-213416.json). Tüm final komut exit kodları [`docs/stage1.5-validation-final.status`](docs/stage1.5-validation-final.status) içinde 0'dır.
7. **Belgeler:** `docs/user-abi.md`, `docs/verification.md`, `TODO.md` ve `README.md` Stage 1 (1.1–1.5) tamamlanma durumu ve sınırlamalarla güncellendi. Curl QEMU kontrolü Bash smoke testine eklendi.
8. **Sınırlar:** Bu, genel curl uyumluluğu değildir. Yalnız açık HTTP ve IPv4 host adları; HTTPS/TLS, IPv6, redirect/proxy, chunk transfer decoding ve genel curl seçenekleri desteklenmez. Kanıtlar QEMU user-mode ağ ortamındadır; fiziksel NIC testi yapılmadı. Daha geniş POSIX/Linux socket uyumluluğu iddia edilmez.
9. **Sonuç:** Aşama 1.5 strict Bash QEMU pozitif/negatif testi, Aşama 1 strict network gate'i, temiz build/check ve Bash/USB/AHCI regresyonlarıyla **PASS**. Tamamlanan kaynak ağacı ZIP olarak teslim edilecektir.
