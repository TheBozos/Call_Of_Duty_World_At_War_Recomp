"""PCSX2's PINE link (its IPC: EmuCore EnablePINE, a TCP port on Windows, PINESlot, 28011 by default; this data folder: 28012): the guest's
memory read and written while it runs. Requests in one message, as PINE batches them.
"""
import socket, struct

READ = {1: 0, 2: 1, 4: 2, 8: 3}   # MsgRead8/16/32/64
WRITE = {1: 4, 2: 5, 4: 6, 8: 7}  # MsgWrite8/16/32/64
FMT = {1: '<B', 2: '<H', 4: '<I', 8: '<Q'}


class Pine:
    def __init__(self, port=28011, host='127.0.0.1', timeout=2.0):
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def close(self):
        self.s.close()

    def _call(self, body, reply_size):
        self.s.sendall(struct.pack('<I', len(body) + 4) + body)
        data = b''
        while len(data) < 4:
            data += self.s.recv(65536)
        size = struct.unpack_from('<I', data)[0]
        while len(data) < size:
            data += self.s.recv(65536)
        if data[4] != 0:
            raise IOError('PINE request failed')
        return data[5:size]

    def read(self, requests):
        """requests: [(address, size)] -> [values], in one message."""
        body = b''.join(struct.pack('<BI', READ[n], a) for a, n in requests)
        data = self._call(body, None)
        out, at = [], 0
        for _, n in requests:
            out.append(struct.unpack_from(FMT[n], data, at)[0])
            at += n
        return out

    def read_bytes(self, address, count):
        """count bytes from address (as 64-bit reads)."""
        words = self.read([(address + 8 * k, 8) for k in range((count + 7) // 8)])
        return b''.join(struct.pack('<Q', w) for w in words)[:count]

    def write(self, writes):
        """writes: [(address, size, value)], in one message."""
        if writes:
            self._call(b''.join(struct.pack('<BI', WRITE[n], a) + struct.pack(FMT[n], v) for a, n, v in writes), None)
