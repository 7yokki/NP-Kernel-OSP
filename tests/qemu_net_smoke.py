#!/usr/bin/env python3
"""Bounded QEMU user-mode networking smoke test; Python standard library only."""
import argparse
import datetime as dt
import json
import pathlib
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time

MAX_PCAP_BYTES = 32 * 1024 * 1024
MAX_FRAME_BYTES = 65535
GATEWAY = socket.inet_aton('10.0.2.2')


def checksum_ok(data):
    if len(data) & 1:
        data += b'\0'
    total = sum(struct.unpack(f'!{len(data) // 2}H', data))
    while total >> 16:
        total = (total & 0xffff) + (total >> 16)
    return total == 0xffff


def parse_dhcp(payload, source_port, dest_port):
    if source_port not in (67, 68) or dest_port not in (67, 68) or len(payload) < 240:
        return None
    if payload[236:240] != b'\x63\x82\x53\x63':
        return None
    xid = struct.unpack_from('!I', payload, 4)[0]
    options = {}
    offset = 240
    while offset < len(payload):
        code = payload[offset]
        offset += 1
        if code == 255:
            break
        if code == 0:
            continue
        if offset >= len(payload):
            break
        length = payload[offset]
        offset += 1
        if length > len(payload) - offset:
            break
        options.setdefault(code, []).append(payload[offset:offset + length])
        offset += length
    types = [item[0] for item in options.get(53, []) if len(item) == 1]
    dns_servers = [socket.inet_ntoa(item[index:index + 4])
                   for item in options.get(6, [])
                   for index in range(0, len(item) - 3, 4)]
    return {'xid': f'{xid:08x}', 'type': types[0] if types else None,
            'chaddr': payload[28:34].hex(':'), 'dns_servers': dns_servers}


def parse_dns(payload, source_port, dest_port):
    if source_port != 53 and dest_port != 53 or len(payload) < 12:
        return None
    identifier, flags, questions, answers, _authority, _additional = struct.unpack_from('!HHHHHH', payload)
    names = []
    offset = 12
    for _ in range(min(questions, 16)):
        labels = []
        total = 0
        while offset < len(payload):
            size = payload[offset]
            offset += 1
            if size == 0:
                break
            if size & 0xc0 or size > 63 or size > len(payload) - offset:
                return {'id': identifier, 'response': bool(flags & 0x8000),
                        'rcode': flags & 0x000f, 'answers': answers, 'qname': None}
            total += size + (1 if labels else 0)
            if total > 253:
                return None
            labels.append(payload[offset:offset + size].decode('ascii', errors='replace').lower())
            offset += size
        else:
            return None
        if offset + 4 > len(payload):
            return None
        offset += 4  # QTYPE and QCLASS
        names.append('.'.join(labels))
    return {'id': identifier, 'response': bool(flags & 0x8000),
            'rcode': flags & 0x000f, 'answers': answers,
            'qname': names[0] if names else None}


def parse_pcap(path):
    size = path.stat().st_size
    if size < 24 or size > MAX_PCAP_BYTES:
        raise ValueError(f'pcap size outside bounds: {size}')
    data = path.read_bytes()
    magics = {
        b'\xd4\xc3\xb2\xa1': '<', b'\xa1\xb2\xc3\xd4': '>',
        b'\x4d\x3c\xb2\xa1': '<', b'\xa1\xb2\x3c\x4d': '>'}
    endian = magics.get(data[:4])
    if endian is None:
        raise ValueError('unsupported pcap magic')
    major, minor, _zone, _sigfigs, snaplen, network = struct.unpack_from(endian + 'HHIIII', data, 4)
    if (major, minor) != (2, 4) or network != 1 or not 1 <= snaplen <= MAX_FRAME_BYTES + 1:
        raise ValueError('unsupported pcap version, link type, or snaplen')
    offset = 24
    dhcp = []
    arp = []
    icmp = []
    dns = []
    tcp = []
    frame_count = 0
    while offset < len(data):
        if len(data) - offset < 16:
            raise ValueError('truncated pcap record header')
        _sec, _frac, captured, original = struct.unpack_from(endian + 'IIII', data, offset)
        offset += 16
        if captured > MAX_FRAME_BYTES or captured > original or captured > len(data) - offset:
            raise ValueError('invalid or truncated captured frame length')
        frame = data[offset:offset + captured]
        offset += captured
        frame_count += 1
        if len(frame) < 14:
            continue
        ethertype = struct.unpack_from('!H', frame, 12)[0]
        if ethertype == 0x0806:
            if len(frame) < 42:
                continue
            htype, ptype, hlen, plen, oper = struct.unpack_from('!HHBBH', frame, 14)
            if htype == 1 and ptype == 0x0800 and hlen == 6 and plen == 4 and oper in (1, 2):
                sender_mac = frame[22:28]
                sender_ip = frame[28:32]
                target_ip = frame[38:42]
                arp.append({'op': oper, 'sender_ip': socket.inet_ntoa(sender_ip),
                            'target_ip': socket.inet_ntoa(target_ip),
                            'sender_mac': sender_mac.hex(':')})
            continue
        if ethertype != 0x0800 or len(frame) < 34:
            continue
        version_ihl = frame[14]
        version, ihl = version_ihl >> 4, (version_ihl & 0x0f) * 4
        if version != 4 or ihl < 20 or 14 + ihl > len(frame):
            continue
        total_length = struct.unpack_from('!H', frame, 16)[0]
        if total_length < ihl or 14 + total_length > len(frame):
            continue
        ip_packet = frame[14:14 + total_length]
        if not checksum_ok(ip_packet[:ihl]):
            continue
        frag = struct.unpack_from('!H', frame, 20)[0]
        if frag & 0x3fff:
            continue
        protocol = frame[23]
        source = frame[26:30]
        dest = frame[30:34]
        payload = frame[14 + ihl:14 + total_length]
        if protocol == 17 and len(payload) >= 8:
            source_port, dest_port, udp_len = struct.unpack_from('!HHH', payload)
            if 8 <= udp_len <= len(payload):
                udp_payload = payload[8:udp_len]
                dns_message = parse_dns(udp_payload, source_port, dest_port)
                if dns_message:
                    dns_message.update({'source_port': source_port, 'dest_port': dest_port,
                                        'source_ip': socket.inet_ntoa(source),
                                        'dest_ip': socket.inet_ntoa(dest)})
                    dns.append(dns_message)
                message = parse_dhcp(udp_payload, source_port, dest_port)
                if message:
                    message.update({'source_port': source_port, 'dest_port': dest_port,
                                    'source_ip': socket.inet_ntoa(source),
                                    'dest_ip': socket.inet_ntoa(dest)})
                    dhcp.append(message)
        elif protocol == 6 and len(payload) >= 20:
            source_port, dest_port, sequence, acknowledgment, offset_flags, window = struct.unpack_from('!HHIIHH', payload)
            tcp_header_length = ((offset_flags >> 12) & 0x0f) * 4
            if tcp_header_length < 20 or tcp_header_length > len(payload):
                continue
            tcp_payload = payload[tcp_header_length:]
            flags = offset_flags & 0x01ff
            entry = {'source': socket.inet_ntoa(source), 'dest': socket.inet_ntoa(dest),
                     'source_port': source_port, 'dest_port': dest_port,
                     'sequence': sequence, 'acknowledgment': acknowledgment,
                     'flags': flags, 'syn': bool(flags & 0x02), 'ack': bool(flags & 0x10),
                     'rst': bool(flags & 0x04), 'fin': bool(flags & 0x01),
                     'payload_len': len(tcp_payload), 'window': window}
            if source_port == 80 or dest_port == 80:
                entry['payload_ascii'] = tcp_payload[:2048].decode('latin1')
            tcp.append(entry)
        elif protocol == 1 and len(payload) >= 8:
            if not checksum_ok(payload):
                continue
            kind, code = payload[0], payload[1]
            if kind in (0, 8) and code == 0:
                identifier, sequence = struct.unpack_from('!HH', payload, 4)
                icmp.append({'type': kind, 'source': socket.inet_ntoa(source),
                             'dest': socket.inet_ntoa(dest), 'id': identifier,
                             'sequence': sequence, 'checksum_ok': True})
    types_by_xid = {}
    for entry in dhcp:
        types_by_xid.setdefault(entry['xid'], set()).add(entry['type'])
    dora_xids = sorted(xid for xid, types in types_by_xid.items() if {1, 2, 3, 5}.issubset(types))
    arp_requests = [entry for entry in arp if entry['op'] == 1 and entry['target_ip'] == '10.0.2.2']
    arp_replies = [entry for entry in arp if entry['op'] == 2 and entry['sender_ip'] == '10.0.2.2']
    echo_requests = [entry for entry in icmp if entry['type'] == 8 and entry['dest'] == '10.0.2.2']
    echo_replies = [entry for entry in icmp if entry['type'] == 0 and entry['source'] == '10.0.2.2']
    reply_keys = {(entry['id'], entry['sequence']) for entry in echo_replies}
    matched_echo = [entry for entry in echo_requests if (entry['id'], entry['sequence']) in reply_keys]
    dns_queries = [entry for entry in dns if entry['dest_port'] == 53 and
                   not entry['response'] and entry['qname'] == 'example.com']
    dns_responses = [entry for entry in dns if entry['source_port'] == 53 and
                     entry['response'] and entry['rcode'] == 0 and entry['answers'] > 0 and
                     entry['qname'] == 'example.com']
    dns_response_keys = {entry['id'] for entry in dns_responses}
    matched_dns = [entry for entry in dns_queries if entry['id'] in dns_response_keys]
    client_syns = [entry for entry in tcp if entry['dest_port'] == 80 and
                   entry['syn'] and not entry['ack']]
    tcp_handshakes = []
    for syn in client_syns:
        syn_acks = [entry for entry in tcp if entry['source'] == syn['dest'] and
                    entry['dest'] == syn['source'] and entry['source_port'] == 80 and
                    entry['dest_port'] == syn['source_port'] and entry['syn'] and entry['ack'] and
                    entry['acknowledgment'] == ((syn['sequence'] + 1) & 0xffffffff)]
        for syn_ack in syn_acks:
            final_acks = [entry for entry in tcp if entry['source'] == syn['source'] and
                          entry['dest'] == syn['dest'] and
                          entry['source_port'] == syn['source_port'] and
                          entry['dest_port'] == 80 and entry['ack'] and not entry['syn'] and
                          entry['sequence'] == ((syn['sequence'] + 1) & 0xffffffff) and
                          entry['acknowledgment'] == ((syn_ack['sequence'] + 1) & 0xffffffff)]
            if final_acks:
                tcp_handshakes.append({'syn': syn, 'syn_ack': syn_ack,
                                       'final_ack': final_acks[0]})
    http_request_bytes = ('GET / HTTP/1.0\r\nHost: example.com\r\n'
                          'Connection: close\r\n\r\n')
    tcp_http_requests = [entry for entry in tcp if entry['dest_port'] == 80 and
                         http_request_bytes in entry.get('payload_ascii', '')]
    response_flows = {}
    for entry in tcp:
        if entry['source_port'] == 80 and entry['payload_len']:
            key = (entry['source'], entry['dest'], entry['source_port'], entry['dest_port'])
            response_flows.setdefault(key, []).append(entry)
    tcp_http_responses = []
    for key, segments in response_flows.items():
        segments.sort(key=lambda entry: entry['sequence'])
        payload = ''.join(entry.get('payload_ascii', '') for entry in segments)
        if re.search(r'HTTP/1\.[01] \d{3}', payload):
            tcp_http_responses.append({'source': key[0], 'dest': key[1],
                                       'source_port': key[2], 'dest_port': key[3],
                                       'payload_ascii': payload})
    return {'frames': frame_count, 'dhcp': dhcp,
            'dhcp_dora_xids': dora_xids, 'arp': arp,
            'gateway_arp_requests': arp_requests, 'gateway_arp_replies': arp_replies,
            'icmp': icmp, 'gateway_echo_requests': echo_requests,
            'gateway_echo_replies': echo_replies, 'matched_echo': matched_echo,
            'dns': dns, 'dns_queries': dns_queries, 'dns_responses': dns_responses,
            'matched_dns': matched_dns, 'tcp': tcp,
            'tcp_http_client_syns': client_syns, 'tcp_http_handshakes': tcp_handshakes,
            'tcp_http_requests': tcp_http_requests,
            'tcp_http_responses': tcp_http_responses}


def terminate(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=4)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('iso', type=pathlib.Path)
    parser.add_argument('--evidence-dir', type=pathlib.Path, default=pathlib.Path('docs'))
    parser.add_argument('--timeout', type=float, default=30.0)
    args = parser.parse_args()
    if not args.iso.is_file() or not 1 <= args.timeout <= 60:
        raise SystemExit('ISO must exist and timeout must be between 1 and 60 seconds')
    args.evidence_dir.mkdir(parents=True, exist_ok=True)
    stamp = dt.datetime.now().strftime('%Y%m%d-%H%M%S')
    pcap_path = args.evidence_dir / f'network-qemu-{stamp}.pcap'
    serial_path = args.evidence_dir / f'network-qemu-{stamp}.log'
    report_path = args.evidence_dir / f'network-qemu-{stamp}.json'
    with tempfile.TemporaryDirectory(prefix='npk-net-qemu-') as temp:
        temp_pcap = pathlib.Path(temp) / 'capture.pcap'
        temp_serial = pathlib.Path(temp) / 'serial.log'
        command = ['qemu-system-x86_64', '-M', 'q35', '-m', '512M', '-smp', '1',
                   '-cdrom', str(args.iso.resolve()), '-display', 'none',
                   '-serial', f'file:{temp_serial}', '-netdev', 'user,id=n0',
                   '-device', 'e1000,netdev=n0', '-object',
                   f'filter-dump,id=f0,netdev=n0,file={temp_pcap}',
                   '-no-reboot', '-no-shutdown']
        process = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + args.timeout
            while time.monotonic() < deadline:
                if process.poll() is not None:
                    stderr = process.stderr.read().decode(errors='replace') if process.stderr else ''
                    raise RuntimeError(f'QEMU exited early: {stderr[-3000:]}')
                if temp_serial.exists():
                    serial = temp_serial.read_text(errors='replace')
                    user_success = ('ring3_socket_read_http_status: HTTP/1.1 200 copied to userspace' in serial and
                                    re.search(r'ring3 process exit status\s+value=0x0+\b', serial))
                    if user_success and temp_pcap.exists():
                        try:
                            live_summary = parse_pcap(temp_pcap)
                            if len(live_summary['tcp_http_responses']) >= 2:
                                break
                        except (OSError, ValueError, struct.error):
                            pass  # QEMU may be midway through writing a pcap record.
                    if ('NETPROBE_FAIL:' in serial or
                            'TCP HTTP self-test failed' in serial or
                            'DNS self-test failed' in serial or
                            'gateway ARP+ICMP echo failed errno' in serial):
                        break
                time.sleep(0.2)
            time.sleep(0.3)
        finally:
            terminate(process)
        serial = temp_serial.read_text(errors='replace') if temp_serial.exists() else ''
        if temp_pcap.exists():
            pcap_path.write_bytes(temp_pcap.read_bytes())
        serial_path.write_text(serial)
        pcap_summary = parse_pcap(pcap_path) if pcap_path.exists() else {
            'frames': 0, 'dhcp': [], 'dhcp_dora_xids': [], 'arp': [],
            'gateway_arp_requests': [], 'gateway_arp_replies': [], 'icmp': [],
            'gateway_echo_requests': [], 'gateway_echo_replies': [], 'matched_echo': [],
            'dns': [], 'dns_queries': [], 'dns_responses': [], 'matched_dns': [],
            'tcp': [], 'tcp_http_client_syns': [], 'tcp_http_handshakes': [],
            'tcp_http_requests': [], 'tcp_http_responses': []}
        required_lines = ['82540EM', 'MAC', 'network worker entered scheduler',
                          'DHCP bound IP=', 'gateway ARP+ICMP echo succeeded',
                          'ping_success: ICMP Echo Reply matched',
                          'DHCP DNS server=10.0.2.3', 'dns_success: example.com=',
                          'tcp_http_success: HTTP/1.',
                          'ring3_socket_read_http_status: HTTP/1.1 200 copied to userspace',
                          'RX packet counter', 'TX packet counter']
        missing_lines = [line for line in required_lines if line not in serial]
        rx_match = re.search(r'\[INFO\] net: RX packet counter\s+value=0x([0-9a-fA-F]+)', serial)
        tx_match = re.search(r'\[INFO\] net: TX packet counter\s+value=0x([0-9a-fA-F]+)', serial)
        dns_success_match = re.search(r'dns_success: example\.com=(\d{1,3}(?:\.\d{1,3}){3})', serial)
        dns_ipv4_valid = False
        if dns_success_match:
            octets = [int(part) for part in dns_success_match.group(1).split('.')]
            dns_ipv4_valid = all(0 <= part <= 255 for part in octets) and any(octets)
        tcp_status_match = re.search(r'tcp_http_success: (HTTP/1\.[01] \d{3}[^\r\n]*)', serial)
        pcap_status_lines = []
        for entry in pcap_summary['tcp_http_responses']:
            match = re.search(r'HTTP/1\.[01] \d{3}[^\r\n]*', entry.get('payload_ascii', ''))
            if match:
                pcap_status_lines.append((entry['source'], match.group(0)))
        resolved_server_ip = dns_success_match.group(1) if dns_success_match else None
        counters = {
            'rx_packets': int(rx_match.group(1), 16) if rx_match else None,
            'tx_packets': int(tx_match.group(1), 16) if tx_match else None,
        }
        results = {
            'date': stamp, 'command': command, 'serial_log': str(serial_path),
            'pcap': str(pcap_path), 'pcap_summary': pcap_summary,
            'missing_serial_markers': missing_lines,
            'netdev_counters': counters,
            'checks': {
                'dhcp_dora': bool(pcap_summary['dhcp_dora_xids']),
                'gateway_arp_request': bool(pcap_summary['gateway_arp_requests']),
                'gateway_arp_reply': bool(pcap_summary['gateway_arp_replies']),
                'gateway_icmp_echo_roundtrip': bool(pcap_summary['matched_echo']),
                'dhcp_bound_log': 'DHCP bound IP=' in serial,
                'ping_success_log': 'ping_success: ICMP Echo Reply matched' in serial and
                                    'gateway ARP+ICMP echo succeeded' in serial,
                'rx_tx_counters_nonzero': bool(counters['rx_packets'] and counters['tx_packets']),
                'dhcp_dns_option_10_0_2_3': any(
                    entry['type'] == 5 and '10.0.2.3' in entry['dns_servers']
                    for entry in pcap_summary['dhcp']),
                'dhcp_dns_table_10_0_2_3': 'DHCP DNS server=10.0.2.3' in serial,
                'dns_udp_query_to_10_0_2_3': any(
                    entry['dest_ip'] == '10.0.2.3' for entry in pcap_summary['dns_queries']),
                'dns_udp_response_from_10_0_2_3': any(
                    entry['source_ip'] == '10.0.2.3' for entry in pcap_summary['dns_responses']),
                'dns_matched_question_response': bool(pcap_summary['matched_dns']),
                'dns_success_dotted_quad': dns_ipv4_valid,
                'tcp_syn': bool(pcap_summary['tcp_http_client_syns']),
                'tcp_syn_ack_and_final_ack': bool(pcap_summary['tcp_http_handshakes']),
                'tcp_three_way_handshake': bool(pcap_summary['tcp_http_handshakes']),
                'tcp_http_request_payload': bool(pcap_summary['tcp_http_requests']),
                'tcp_http_response_payload': bool(pcap_summary['tcp_http_responses']),
                'tcp_destination_matches_dns': bool(resolved_server_ip and any(
                    entry['dest'] == resolved_server_ip for entry in pcap_summary['tcp_http_client_syns'])),
                'tcp_http_success_status_logged': bool(tcp_status_match),
                'tcp_http_logged_status_matches_pcap': bool(tcp_status_match and any(
                    status == tcp_status_match.group(1) for _ip, status in pcap_status_lines)),
                'ring3_socket_read_copied_http_200':
                    'ring3_socket_read_http_status: HTTP/1.1 200 copied to userspace' in serial,
                'netprobe_exit_status_zero': bool(re.search(
                    r'ring3 process exit status\s+value=0x0+\b', serial)),
                'ring3_probe_second_tcp_transaction':
                    len(pcap_summary['tcp_http_handshakes']) >= 2 and
                    len(pcap_summary['tcp_http_requests']) >= 2 and
                    len(pcap_summary['tcp_http_responses']) >= 2,
                'netprobe_dns_tcp_pcap_evidence': bool(
                    pcap_summary['matched_dns'] and pcap_summary['tcp_http_handshakes'] and
                    pcap_summary['tcp_http_requests'] and pcap_summary['tcp_http_responses'] and
                    resolved_server_ip and any(
                        entry['dest'] == resolved_server_ip for entry in pcap_summary['tcp_http_client_syns'])),
            },
        }
        report_path.write_text(json.dumps(results, indent=2) + '\n')
        print(json.dumps(results, indent=2))
        failures = [name for name, passed in results['checks'].items() if not passed]
        if failures:
            print(f'FAIL: {", ".join(failures)}; evidence: {serial_path}, {pcap_path}, {report_path}', file=sys.stderr)
            raise SystemExit(1)
        print(f'[QEMU] PASS: DHCP, ARP/ICMP, matched UDP/53 DNS, TCP three-way handshake and HTTP request/response; {len(pcap_summary["dhcp"])} DHCP messages, {pcap_summary["frames"]} frames')


if __name__ == '__main__':
    main()
