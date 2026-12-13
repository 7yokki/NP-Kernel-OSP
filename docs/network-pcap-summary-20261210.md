

## Son kaynakla yapılan strict tekrar

`make test-net-qemu` son kez mevcut `restore_kernel_frame` kaynak durumuyla çalıştırıldı. Run `20261210-175349` PCAP'inde 5 frame ve DHCP DORA/XID `00000000` var. Gateway ARP request/reply ve ICMP frame'i yok. JSON'da `dhcp_bound_log=false`, `ping_success_log=false`, `rx_packets=null`, `tx_packets=null`; kabul listesi `gateway_arp_request`, `gateway_arp_reply`, `gateway_icmp_echo_roundtrip`, `dhcp_bound_log`, `ping_success_log` ve `rx_tx_counters_nonzero` maddelerini eksik raporluyor. Dolayısıyla hedef exit 2/FAIL döndü. Kayıtlar: [`network-stage1.1-final-strict-qemu-run.log`](network-stage1.1-final-strict-qemu-run.log), [`network-qemu-20261210-175349.log`](network-qemu-20261210-175349.log), [PCAP](network-qemu-20261210-175349.pcap), [JSON](network-qemu-20261210-175349.json).

Strict hedef hata verdiğinden ardından `make clean && make -j2 all` ayrıca çalıştırıldı ve varsayılan `NPK_NET_BOOT_SELFTEST=0` build başarıyla tamamlandı. Build kaydı [`network-stage1.1-final-default-build.log`](network-stage1.1-final-default-build.log). Aşama 1.1 geçmedi; DNS/Aşama 1.2 başlatılmadı. Fiziksel NIC testi yapılmadı.
