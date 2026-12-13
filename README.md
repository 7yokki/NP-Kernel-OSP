# NPKernel

NPKernel (**No Problem Kernel**), gelecekte geliştirilecek **NPOS** işletim sisteminin x86_64 çekirdeğidir. Limine ile BIOS ve UEFI üzerinden açılır, GOP framebuffer üzerinde yazar, ring-3 süreçleri çalıştırır, Linux x86_64 syscall numaralarını ve register çağrı sözleşmesini kullanır, lwIP tabanlı bir ağ yığınına sahiptir ve `/bin/bash.elf` ile `/bin/curl.elf` gibi küçük kullanıcı alanı programlarını taşır.

Proje monolitik fakat modüler bir çekirdek düzenini izler. Hedef, donanıma yakın çalışma ile okunabilir C alt sistemlerini dengelemektir; assembly yalnızca giriş, bağlam geçişi ve kesme yollarında kullanılır.

> **Uyumluluk sınırı:** Linux syscall numaralarının kullanılması tek başına Linux kullanıcı alanı ikili dosyalarıyla uyumluluk anlamına gelmez. NPKernel tam Linux/POSIX uyumluluğu iddia etmez; her alt sistem belgelenmiş, sınırlı (bounded) bir alt küme sunar.

> **Tasarım sınırı:** NPKernel pencere yöneticisi, masaüstü, sprite, imleç veya başka bir GUI katmanı çizmez. Kernel yalnızca güvenli bir framebuffer lease'i ve yapılandırılmış girdi olayları sağlar; compositor ve GUI userspace sorumluluğudur.

Bu README, 10–13 Aralık 2026 arasındaki değişiklikleri ve güncel durumu özetler. Ayrıntılı kanıtlar `docs/` altındaki doğrulama kayıtlarındadır.

## Durum özeti

| Alt sistem | Durum | Güncel kapsam |
|---|---|---|
| Boot | Çalışıyor | Limine ile BIOS CD ve UEFI CD boot; higher-half ELF yükleme |
| GOP/TTY | Çalışıyor | 1024×768×32 hedefi, 10×16 kalın bitmap font, 2× hücre ölçeği, satır tabanlı blocking TTY `read(0)`, raw/poll girdi |
| VGA ve log | Çalışıyor | VGA text fallback, GOP konsolu, COM1 seri log, panic handler |
| GDT/IDT/TSS | Çalışıyor | Ring 0/Ring 3 descriptor'ları, TSS/RSP0, IST, 256 IDT gate'i |
| Kesme ve timer | Çalışıyor | PIC remap, IRQ1 klavye, IRQ12 PS/2 fare, IRQ0 PIT 100 Hz, GPR'leri tam saklayan preemption frame'i |
| PMM/VMM | Çalışıyor | Refcount'lu 4 KiB PMM, root-aware 4 seviyeli paging, user-range ve copyin/copyout |
| Kernel heap | Çalışıyor | `kmalloc`, `kcalloc`, `kfree`; geçersiz ve double-free kontrolleri |
| ELF64 | Çalışıyor | ET_EXEC/ET_DYN, sınır ve çakışma doğrulaması, W^X, NX, rollback; sınırlı `PT_INTERP`/`PT_DYNAMIC` handoff ve auxv |
| Process/scheduler | Çalışıyor (BSP) | PID/TID/TGID, kernel stack, gerçek context switch, timer tabanlı preemption; sınırlı `clone` ve `exit_group` |
| VMA/mmap | Çalışıyor | Anonymous ve file-backed `mmap`, initramfs lazy fault, sınırlı shared/device mapping, `munmap`, `mprotect`, `brk`, stack growth |
| Fork/COW | Çalışıyor | `fork`, düşük yarı adres alanı kopyası, copy-on-write |
| Exit/wait | Çalışıyor | Zombie süreç, `wait4`/waitpid, adres alanı/VMA/FD/stack temizliği |
| VFS/initramfs | Çalışıyor | CPIO `newc`, sınırlı dizin hiyerarşisi, refcount'lu open handle, paylaşımlı offset, pipe, `poll`/`ppoll`/level-triggered `epoll` |
| Persistent NPKFS | Sınırlı | `/persist`; AHCI DMA tercihli, ATA PIO yedekli; create/read/write/truncate/append, flush, checksum; veri journaling ve güç kesintisi garantisi yok |
| `/proc` | Temel | Süreç/thread/bellek bilgisi; `/proc/netinfo` salt okunur NIC ve ağ durumu |
| AHCI | Temel | Tek port SATA DMA; LBA28 sınırı; ATAPI/NCQ yok |
| xHCI / USB HID | Sınırlı | Boot protokollü klavye; 12 Aralık itibarıyla boot protokollü fare sürücüsü ve 13 Aralık itibarıyla `USB_DEBUG=1` durum panosu dosyaları mevcut (bkz. 6. bölüm) |
| SMP | Hazırlık | Limine MP ile `-smp 2` altında 2 CPU online; AP'ler idle döngüsünde; per-CPU run queue, IPI/APIC timer ve migration yok |
| Ağ | **Aşama 1.1–1.5 tamamlandı (sınırlı)** | QEMU e1000 → netdev → lwIP 2.1.3 (`NO_SYS=1`, tek worker); DHCP, ARP/ICMP, DNS, TCP/HTTP, Ring-3 IPv4 TCP/UDP socket ABI, `/bin/curl.elf` ile açık HTTP. HTTPS/TLS yok. RTL8168B yalnız XID tanıma. |
| Klavye/girdi | Çalışıyor | PS/2 set-1 Türkçe Q ve USB HID boot klavye; AltGr ile Euro; yapılandırılmış tuş ve fare olayları |
| Userland shell | Sınırlı | `/bin/bash.elf` ring 3'te; minimal freestanding libc; satır düzenleyici; sınırlı built-in komutlar; harici `.elf` çalıştırma; `-c` ve script modu |
| PCI | Temel | Config mechanism #1 ile bus/device/function keşfi; sürücü eşleştirme Device Manager üzerinden |
| ACPI | Çalışıyor | RSDT/XSDT, FADT/DSDT `_S5_`, MADT/IOAPIC SCI, PM1 soft-off |
| Linux ABI | Kademeli | Desteklenmeyen syscall'lar `-ENOSYS`; desteklenen yollar aşağıda |

## Bu dönemdeki değişiklikler (10–13 Aralık 2026)

Bu bölüm, arşivdeki kaynak ağacına bakılarak hazırlanmıştır. Arşivde `.git` geçmişi yoktur; değişiklikler `agent.md` (çalışma günlüğü), `docs/`, `TODO.md`, dosya zaman damgaları ve kaynak dosyalarının kendisinden çıkarılmıştır. Satır sayıları ve dosya listesi bu incelemeye dayanır.

### 1. Scheduler ve bağlam geçişi düzeltmeleri (10 Aralık)

- **`arch/x86_64/entry.asm`:** `context_restore` ve `context_switch`, kaydedilen RIP'e doğrudan atlar ve RSP'yi çağrı sonrası konuma getirir. Askıda kalan continuation'ın dönüş adresi slot'una bağımlılık kaldırıldı. `context_save` dışa aktarıldı.
- **`src/proc/process.c`:** `scheduler_preempt()` içindeki deneysel Ring-3 syscall continuation `context_save` yolu kaldırıldı. Kaydedilen kullanıcı çerçevesinin CS değerini teşhis eden tek seferlik kayıt eklendi.
- **`src/arch/timer.c`:** `timer_sleep_ticks()` bekleme sırasında scheduler'ın bekleyen durumunu kontrol eder ve güvenli bir kernel çağrı sınırında `scheduler_yield()` çağırır.
- **`src/arch/irq.c`:** `restore_interrupt_frame` denemesi erken `#GP` verdiği için geri alındı; mevcut kaynakta yoktur.
- **Sonuç:** Build, `make test-bash-qemu`, `make test-usb-qemu` ve `make test-ahci-qemu` geçti. Kanıtlar: `docs/yield-context-*.log`, `docs/worker-selection-*.log`.

Scheduler düzeltmelerinden sonra bulunan bir sorun da kaydedilmiştir: Ring-3 syscall continuation'ı ile user-to-user yield arasında eksik bir continuation kaydı vardı; `timer_sleep_ticks()` içindeki güvenli yield sınırı bunu çözdü.

### 2. Ağ yığını: Aşama 1.1–1.5

Ağ çalışması sırasında üç mimari karar kullanıcı tarafından onaylanmıştır (`docs/net-stack-design.md`):

1. lwIP `NO_SYS=1` raw API üzerinde çalışır; tüm lwIP ve PCB erişimi tek bir ağ worker'ındadır.
2. e1000 sürücüsü `ahci.c` örüntüsündeki `devmgr_register_driver` eşleştirmesine taşındı.
3. lwIP iç invariant ihlalleri panic olarak kalır; güvenilmeyen ağ girdisinin tetikleyebildiği durumlar düşürülüp sayaçlanır. `third_party/lwip` değiştirilmedi.

| Aşama | Ne eklendi | Doğrulama |
|---|---|---|
| 1.1 | e1000 RX/TX polling → `netdev` → lwIP. ICMP raw callback'indeki hata düzeltildi: callback paketi IPv4 başlığıyla aldığı hâlde ICMP alanlarını başlıktan okuyordu; artık IHL'ye göre doğru offset kullanılır. `netstack_ping_once()` beklerken her turda `netdev_poll_all()` ve `netstack_poll()` çağrılır. | `make test-net-qemu` PASS: DHCP bound, gateway ARP, ICMP round-trip, `ping_success`, pozitif RX/TX sayaçları. Kanıt: `docs/network-qemu-20261210-191837.*` |
| 1.2 | Çekirdek içi DNS: `netstack_dns_resolve()` (`dns_gethostbyname()`, en çok 300 tick). DHCP option 6 (`10.0.2.3`) lwIP DNS tablosuna yazılır ve doğrulanır. Boot self-test `example.com` çözer. | PASS: `dns_success: example.com=104.20.23.154`, UDP/53 sorgu-yanıt eşleşmesi. Kanıt: `docs/netstack-dns-net-qemu.log` |
| 1.3 | Çekirdek içi TCP/HTTP probe: `netstack_tcp_http_probe()`, lwIP raw TCP API; RX en çok 1024 byte, status line 128 byte, timeout 1000 tick. | PASS: `tcp_http_success: HTTP/1.1 200 OK`; tek TCP/80 el sıkışması. Kanıt: `docs/netstack-tcp-net-qemu.log` |
| 1.4 | Ring-3 IPv4 socket ABI (bkz. aşağıdaki tablo). 16 socket slot'u, sabit RX/TX ring buffer, socket durum kilidi; socket FD'leri ortak VFS open-handle modeline bağlı; `poll`/`epoll` readiness yolları. Kullanıcı tamponları `copyin`/`copyout` ile işlenir. | PASS, 25/25 kontrol: Ring-3 `socket → connect → write → read` ile HTTP 200 userspace'e kopyalandı; UDP DNS PCAP'te eşleşti. Kanıt: `docs/stage1.4-net-qemu.log` |
| 1.5 | `/bin/curl.elf` (`user/curl.c`, `user/curl_start.asm`). Bash'in harici ELF yolu `curl http://example.com/` komutunu çalıştırır. En çok 16 KiB yanıt stdout'a yazılır. HTTPS ve desteklenmeyen şemalar hata mesajı ve sıfır olmayan çıkış koduyla reddedilir. | PASS: `Example Domain` gövdesi FD 1'e yazıldı; HTTPS denemesi exit 1 ile sonlandı; strict ağ kapısı 40 frame. Kanıt: `docs/stage1.5-test-bash-qemu.log` |

**Socket syscall'ları** (`include/npk/syscall.h` ile doğrulandı):

| Numara | Syscall | Kapsam |
|---|---|---|
| 41 | `socket` | Yalnız IPv4; TCP stream ve UDP datagram |
| 42 | `connect` | İstemci tarafı; server API'si (`bind`/`listen`/`accept`) yok |
| 44 | `sendto` | Kernel-owned bounded tampon üzerinden |
| 45 | `recvfrom` | Veri gelene kadar yield/sleep; `O_NONBLOCK` ile `-EAGAIN` |

`user/libc/netdb.c` içindeki `gethostbyname()` ve `user/libc` içindeki `socket`/`connect`/`send`/`recv` sarmalayıcıları bu ABI'yi kullanır. `setsockopt`/`getsockopt` güvenli `-ENOPROTOOPT` stub'larıdır.

**Ağ sınırları:** AF_UNIX/IPv6 yok; HTTPS/TLS yok; yönlendirme, proxy, chunked transfer decoding ve genel curl seçenekleri yok. Tüm kanıtlar QEMU user-mode ağında alındı; fiziksel e1000, RTL8168B veya RTL8111B üzerinde test yapılmadı.

**Önceki FAIL kaydı:** `docs/network-stage-1.1-report.md` 1.1 aşamasının ilk denemelerinde FAIL durumunu kaydeder. Bu rapor tarihsel bir anlık görüntüdür; ICMP callback düzeltmesinden sonra 1.1 PASS oldu.

### 3. Kullanıcı alanı

- **`user/curl.c` (129 satır):** URL host/path/port sınırları, port taşma kontrolü, CR/LF reddi, 1280 byte istek tamponu, 16 KiB yanıt tamponu, tüm hata yollarında socket kapatma.
- **`user/bash.c` (693 satır):** Harici ELF yürütme yolu `/bin/curl.elf` ile birlikte genişletildi; `-c` ve script modu korunuyor.
- **`user/libc/netdb.c` (85 satır, 11 Aralık):** `gethostbyname()` sarmalayıcısı.
- **`tools/make_initramfs.py` (62 satır):** `/bin/curl.elf`ı initramfs'e paketler; `NPK_NETPROBE=1` ile `netprobe.elf` de eklenir.
- **`tests/netprobe.c`, `tests/netprobe_start.asm`:** Yalnız ağ testleri için; varsayılan build'e girmez.

### 4. Derleme sistemi ve test kapıları (`Makefile`, 12 Aralık)

Makefile değişkenleri:

| Değişken | Varsayılan | Anlamı |
|---|---:|---|
| `NPK_ENABLE_USER_SHELL` | `1` | `/bin/bash.elf` ring 3'te başlar |
| `NPK_ENABLE_USER_DEMO` | `0` | Eski smoke payload'ı |
| `NPK_NET_BOOT_SELFTEST` | `0` | Açılırsa boot'ta ping, DNS ve TCP/HTTP self-test çalışır |
| `NPK_NETPROBE` | `0` | `netprobe.elf` initramfs'e eklenir |

`make test-net-qemu` akışı: `make clean` → self-test açık build → `tests/qemu_net_smoke.py` → `make clean` → varsayılan build. Böylece kapı sonrasında her zaman temiz varsayılan bir ağaç kalır. Python kapısı DHCP DORA, ARP, ICMP, DNS, TCP el sıkışması, HTTP yükü ve PCAP doğrulamasını yapar (`tests/qemu_net_smoke.py`, 418 satır).

Ana test hedefleri: `test-netdev` (59 kontrol), `test-device-manager` (12/12), `test-elf-corpus` (38 vaka), `test-user-libc`, `test-bash-qemu`, `test-usb-qemu`, `test-ahci-qemu`, `test-net-qemu`.

### 5. Belge güncellemeleri

- **Yeni:** `docs/net-stack-design.md` (ağ mimarisi, sabit sınırlar, eşzamanlılık), `docs/network-pcap-summary-20261210.md`, `docs/network-stack-research.md`, `docs/network-smp-research.md`.
- **Güncellenen:** `docs/verification.md` (10 Aralık ağ bölümleri), `docs/user-abi.md`, `docs/syscalls.md`, `docs/v0.3-audit.md`, `TODO.md`, `agent.md`.
- **Tarihsel kayıt:** `docs/network-stage-1.1-report.md`.

Ağ sınırları (`docs/net-stack-design.md`): en çok 8 netdev, 1518 byte Ethernet frame, 1500 byte MTU, e1000 için 16/16 RX/TX descriptor, lwIP heap 64 KiB, 24 pbuf, 8 UDP PCB, 8 TCP PCB, 32 TCP segment, 16 timeout kaydı.

### 6. 11–13 Aralık: günlüğe geçirilmemiş değişiklikler

`agent.md`, `TODO.md` ve `docs/verification.md` bu tarihlerdeki değişiklikleri kaydetmemiştir. Aşağıdaki liste yalnızca dosya zaman damgaları ve dosya başlıklarından çıkarılmıştır; içerik ayrıntılı olarak doğrulanmadı.

| Tarih | Dosya | Görünen amaç |
|---|---|---|
| 11 Dec | `src/drivers/gop.c` | Framebuffer sürücüsü değişikliği |
| 11 Dec | `src/drivers/r8169.c` | RTL8168/8111 XID tanıma sürücüsü |
| 11 Dec | `src/device/device_manager.c`, `include/npk/device_manager.h` | Device Manager değişikliği |
| 11 Dec | `user/libc/netdb.c` | `gethostbyname()` sarmalayıcısı (Aşama 1.4 ile uyumlu) |
| 11 Dec | `npkerneltree.txt` | Ağaç dökümü (51 KB) |
| 12 Dec | `src/log.c`, `src/console.c`, `include/npk/console.h` | Log ve konsol değişiklikleri |
| 12 Dec | `src/drivers/mouse.c` | PS/2 fare sürücüsü değişikliği |
| 12 Dec | `src/drivers/usb_generic_mouse.c` (323 satır), `include/npk/usb_generic_mouse.h` | USB HID boot fare sürücüsü |
| 12 Dec | `include/npk/usb_generic_keyboard.h` | USB klavye durum yapısı |
| 12 Dec | `Makefile` | Derleme değişikliği (içeriği ayrıca doğrulanmadı) |
| 12 Dec | `dns.pcap`, `nplogs.txt` | Yakalama ve seri log dosyaları (kök dizinde) |
| 13 Dec | `src/drivers/usb_generic_keyboard.c`, `src/drivers/usb.c`, `include/npk/usb.h`, `src/drivers/xhci.c` | USB/xHCI değişiklikleri |
| 13 Dec | `src/drivers/usb_status.c` (410 satır), `include/npk/usb_status.h` | `USB_DEBUG=1` ile etkin USB durum panosu; GOP üzerinde sabit satırlar |
| 13 Dec | `src/kernel.c` | Açılışta `console_clear()` ve `usb_status_init()` çağrıları; konsol log çıkışı kapatılıyor |

Bu değişiklikler için doğrulama kaydı (QEMU logu veya test sonucu) arşivde yoktur. Üzerlerinde test yapılana kadar durumları "belirsiz" kabul edilmelidir.

## Dizin yapısı

```text
npkernel/
├── Makefile
├── README.md
├── LICENSE              # MIT
├── TODO.md              # Kernel kapsamı kontrol listesi
├── agent.md             # Aşama bazlı çalışma günlüğü (Türkçe)
├── nplogs.txt           # Seri boot logu (örnek çıktı; değişiklik günlüğü değildir)
├── npkerneltree.txt     # Kaynak ağacı dökümü
├── linker.ld
├── limine.conf
├── arch/x86_64/         # entry.asm: giriş, syscall, context switch, kesme stub'ları
├── boot/                # Limine istekleri ve boot handoff
├── include/npk/         # Kernel genel arayüzleri (netstack.h, netdev.h, socket, usb_*, ...)
├── src/
│   ├── arch/            # PIC, IDT, GDT, timer, IRQ
│   ├── drivers/         # TTY/GOP, VGA, klavye, PS/2 fare, PCI, AHCI, e1000, r8169, xHCI, USB HID
│   ├── device/          # Device Manager ve cihaz kataloğu
│   ├── exec/            # Güvenli ELF64 yükleyici
│   ├── fs/              # CPIO VFS, NPKFS, /proc
│   ├── memory/          # PMM, VMM, VMA, COW, heap
│   ├── net/             # netdev, netstack (lwIP worker), socket, lwip_port
│   ├── proc/            # Süreç, thread ve scheduler
│   ├── syscall/         # Linux x86_64 uyumlu dispatcher
│   ├── console.c, log.c, panic.c, kernel.c
├── third_party/lwip/    # lwIP 2.1.3 (değiştirilmedi)
├── user/                # bash.c, curl.c, mmap/fork/hello örnekleri, freestanding libc
├── initramfs/           # Initramfs'e eklenen dosyalar
├── tests/               # Host testleri ve QEMU smoke betikleri (Python)
├── tools/               # make_initramfs.py ve yardımcılar
├── docs/                # Tasarım, ABI, doğrulama kayıtları ve QEMU logları
└── build/               # Üretilen ELF, ISO, sembol ve test çıktıları (limine git deposu içerir)
```

## Derleme ve çalıştırma

Ubuntu/Debian üzerinde `gcc`, `clang`, `lld`, `nasm`, `qemu-system-x86`, `xorriso`, `mtools`, `git`, `make`, `binutils` ve `python3` gereklidir. Limine, derleme sırasında `build/limine` altına alınır.

```bash
cd npkernel
make clean
make -j2 all disk        # ISO ve kalıcı disk imajı
make check               # Host tarafı kernel derleme kontrolü
make run                 # SeaBIOS / legacy PC
make run-uefi            # OVMF / UEFI (OVMF yolu Makefile'da /usr/share/OVMF/OVMF_CODE_4M.fd)
make debug
```

Ağ kapısı ve regresyon testleri:

```bash
make test-net-qemu       # DHCP, ARP, ICMP, DNS, TCP/HTTP, socket ve PCAP kapısı
make test-bash-qemu      # Shell, curl HTTP pozitif ve HTTPS negatif testi
make test-usb-qemu       # USB HID klavye (QMP tuş enjeksiyonu)
make test-ahci-qemu      # AHCI ve NPKFS
make test-netdev test-device-manager test-elf-corpus test-user-libc
```

Varsayılan build `/bin/bash.elf` ile açılır. Shell'i kapatmak için `make NPK_ENABLE_USER_SHELL=0` kullanın. Ağ self-test'i için `make NPK_NET_BOOT_SELFTEST=1`. Doğrulama için QEMU seri çıktısı en güvenilir kanaldır.

## Ring-3 shell

Normal boot, Limine'in GOP framebuffer'ını siyah bir terminal yüzeyi olarak hazırlar ve `/bin/bash.elf`'i ring 3'te başlatır. Shell proje içi freestanding başlıkları ve `user/libc` runtime'ını kullanır; FD 0 raw/poll girdi, FD 1/2 stdout/stderr'dir. Backspace ve Türkçe UTF-8 echo desteklenir.

Yerleşik komutlar: `help`, `echo`, `clear`, `pwd`, `cd`, `ls`, `cat`, `head`, `wc`, `stat`, `touch`, `cp`, `uname`, `free`, `ps`, `whoami`, `true`, `false`, `exit`, `exec`, `jobs`, `wait`.

Harici `/bin/*.elf` komutları child süreç olarak çalışır; `curl http://example.com/` açık HTTP GET yapar. Yazılabilir dosyalar `/persist` ile sınırlıdır. GNU Bash uyumluluğu, pipeline ve globbing yoktur.

## Desteklenen syscall yolları

Linux x86_64 ABI'de syscall numarası `RAX`, argümanlar `RDI, RSI, RDX, R10, R8, R9` üzerinden gelir. Tam liste ve sınırlar için [docs/syscalls.md](docs/syscalls.md) ve [docs/user-abi.md](docs/user-abi.md).

| Aile | Uygulanan yollar |
|---|---|
| Dosya ve metadata | `read`, `write`, `open`, `openat(AT_FDCWD)`, `close`, `fstat`, `stat`, `lseek`, `getdents64`, `getcwd`, `chdir`, `readlink`, `fsync`, `fdatasync`, `sync` |
| Süreç/IPC | `getpid`, `gettid`, `fork`, `execve`, `exit`, `exit_group`, `set_tid_address`, `wait4`, sınırlı `clone`, `futex` (WAIT/WAKE, timeout, EINTR) |
| Bellek ve TLS | `mmap`, `munmap`, `mprotect`, `brk`, `arch_prctl`; lazy allocation, COW, W^X, per-thread FS/GS |
| I/O | `readv`, `writev`, `pipe`, `dup`, `dup2`, `fcntl`, `sched_yield`, `poll`, `ppoll`, `epoll` (level-triggered), TTY `ioctl` |
| Sinyal | `rt_sigaction`, `rt_sigprocmask`, `kill`, `tgkill`, `rt_sigqueueinfo`, `rt_tgsigqueueinfo`, `SA_SIGINFO`, `rt_sigreturn` |
| Ağ | `socket` (41), `connect` (42), `sendto` (44), `recvfrom` (45) |
| Zaman ve sistem | `clock_gettime`, `nanosleep`, `uname`, `/proc` yolları |

Desteklenmeyen syscall'lar `-ENOSYS` döndürür. Geçersiz kullanıcı adresleri `-EFAULT` ile reddedilir.

## Mimari ve ABI kararları

- Kernel C kaynakları `--target=x86_64-unknown-none-elf`, `-ffreestanding`, `-fno-pie`, `-mno-red-zone`, `-fno-stack-protector`, `-mcmodel=kernel` ve SSE/MMX kapalı seçeneklerle derlenir. Kesmeler SysV red zone'ı koruyamadığı için red zone kullanılmaz.
- Assembly NASM Intel sözdizimi kullanır.
- GDT'de ring-0 ve ring-3 selector'ları ayrıdır; `SYSCALL` girişi `SWAPGS` ile kernel stack'e geçer; dönüş `IRETQ` ile yapılır.
- Yeni kullanıcı adres alanları yalnızca kernel'in üst yarı PML4 dallarını devralır; kullanıcı low-half eşlemeleri özel page-table dallarında kurulur.
- Kullanıcı kaynaklı CPU exception'ları kernel'i panic'e sürüklemez: lazy allocation, stack growth ve COW çözülür; çözülemeyenler ilgili süreci sinyal veya sonlandırma ile sonuçlandırır.
- Ağ worker'ı dışında hiçbir kod lwIP yapılarına dokunmaz; `netstack_lock` tek yönlü bir kilit sırası kullanır.

## Bilinen sınırlar

- **Tam SMP yok:** AP'ler idle döngüsünde; scheduler yalnızca BSP'de çalışır. Per-CPU run queue, IPI/APIC timer ve migration yoktur.
- **Ağ:** HTTPS/TLS, IPv6, server socket API'si, yönlendirme ve gerçek donanım testi yoktur.
- **Dosya sistemi:** NPKFS veri journaling ve gerçek güç kesintisi tutarlılığı sağlamaz. Kalıcı dizin ağacı yoktur; dizin hiyerarşisi yalnızca salt okunur initramfs'te bounded çalışır.
- **Thread runtime:** Robust list, PI/requeue/bitset futex'leri ve tam pthread/Rust runtime semantiği yoktur.
- **Sinyal:** `rt_sigtimedwait`/sigwait ailesi ve iç içe (nested) signal frame yoktur.
- **Dinamik ELF:** Kernel interpreter handoff yapar; `DT_NEEDED`, sembol çözümleme ve relocation userspace `ld.so` sorumluluğudur.
- **USB:** Çok arayüzlü aygıtlar, hub, hotplug ve SuperSpeed yoktur. Yalnızca boot protokollü HID klavye ve fare yolu bulunur.
- **Donanım:** Fiziksel e1000, RTL8168B/RTL8111B ve AHCI üzerinde ağ/depolama doğrulaması yapılmadı; kanıtlar QEMU'dadır.
- **Girdi/grafik:** GPU, compositor protokolü, çoklu girdi yönlendirme ve hotplug yoktur.

## Bilinen tutarsızlıklar ve belge bakımı

Bu README yazılırken kaynaklardaki çelişkiler tespit edildi. Bunlar belgeleri düzeltmek için bir liste olarak tutuluyor:

1. **`docs/v0.3-audit.md` eski:** Ağ satırı hâlâ "Socket ABI, DNS/TCP kullanımı ve gerçek NIC testi yok" diyor. Aşama 1.2–1.5 tamamlandığı için bu satır güncellenmeli; gerçek NIC testi hâlâ yok.
2. **`docs/net-stack-design.md` birleştirme durumu:** Belge ağ dalının "Aşama 1.4 sonrası ana ağa birleştirileceğini" söylüyor. Arşivde `.git` olmadığından birleştirmenin yapılıp yapılmadığı doğrulanamadı.
3. **`docs/syscalls.md`:** "Son kaynak kontrolü: 2026-12-10" yazıyor; 11–13 Aralık değişiklikleri (özellikle USB ve sürücü dosyaları) henüz yansıtılmadı.
4. **`docs/network-stage-1.1-report.md`:** FAIL durumunu gösterir; bu tarihsel kayıt olarak kalabilir, ama `docs/verification.md` ile çelişmemesi için üstüne "güncel durum için verification.md" notu eklenmeli.
5. **`agent.md` adı yanıltıcı:** Dosya bir agent talimatı değil, aşama bazlı çalışma günlüğüdür.
6. **`nplogs.txt` adı yanıltıcı:** Bir seri boot logudur; değişiklik günlüğü değildir.
7. **Kök dizindeki `dns.pcap`:** Yakalama dosyası `docs/` veya `build/` altına taşınmalı.
8. **`build/` dizini:** Üretilen ISO, ELF ve test çıktılarını içerir; sürümlenmemeli. `build/limine` içinde ayrı bir `.git` deposu bulunuyor.
9. **11–13 Aralık değişiklikleri:** Yukarıdaki tablo gibi, `TODO.md` ve `docs/verification.md`'ye bir doğrulama girişi eklenmeli.

## Geliştirme notu

NPKernel büyük ölçüde yapay zekâ araçlarıyla geliştirilmiştir; proje planlaması ve yönlendirmesi insan tarafından yapılmıştır. Bu notun amacı kullanılan yöntemi açıkça belgelemektir. Kodun doğruluğu, ilgili QEMU kayıtları ve test çıktılarıyla ayrıca değerlendirilmelidir.

## Lisans

NPKernel, [PolyForm ... License](LICENSE) ile yayımlanır. Telif: NPKernel katkıcıları (2026).

## Referanslar

[1]: https://www.kernel.org/doc/html/latest/arch/x86/entry_64.html "Linux x86_64 entry documentation"
[2]: https://refspecs.linuxfoundation.org/elf/gabi4+/contents.html "System V ABI ELF specification"
[3]: https://github.com/Limine-Bootloader/Limine/blob/v12.x/CONFIG.md "Limine configuration documentation"
[4]: https://uefi.org/specifications "UEFI specifications"
[5]: https://uefi.org/htmlspecs/ACPI_Spec_6_4_html/04_ACPI_Hardware_Specification/ACPI_Hardware_Specification.html "ACPI Hardware Specification"
