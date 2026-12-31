"""Run with the built png-thumbnailer.service ExecStart and nemo-png-thumbnailer binary."""

import concurrent.futures
import os
import socket
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def request(path, tag=b'P'):
    with socket.socket(socket.AF_UNIX) as client, path.open('rb') as image:
        client.settimeout(2)
        client.connect('test.sock')
        socket.send_fds(client, [tag], [image.fileno()])
        with client.makefile('rb') as stream:
            return stream.read(5 + 256 * 256 * 4 + 1)


def pixels(path, channels):
    fmt = 'rgba:-' if channels == 4 else 'rgb:-'
    return subprocess.check_output(['magick', path, '-depth', '8', fmt])


def check(launcher, binary):
    expected = {}
    for fmt, size, color, width, height, channels in [
        ('PNG32', '512x512', 'red-none', 256, 256, 4),
        ('PNG8', '128x64', 'blue-none', 256, 128, 4),
        ('PNG24', '511x513', 'green-blue', 255, 256, 3),
    ]:
        path = Path(fmt + '.png')
        subprocess.run(['magick', '-size', size, 'gradient:' + color, f'{fmt}:{path}'], check=True)
        subprocess.run(['gdk-pixbuf-thumbnailer', '-s', '256', path.absolute(), 'ref.png'], check=True)
        reference = pixels('ref.png', channels)
        assert len(reference) == width * height * channels
        subprocess.run([binary, '256', path, 'standalone'], check=True)
        assert pixels('standalone', channels) == reference
        expected[path] = struct.pack('>HHB', width, height, channels) + reference

    subprocess.run(['magick', '-size', '48x48', 'gradient:red-none', 'PNG64:deep.png'], check=True)
    Path('invalid.png').write_bytes(b'not a PNG')
    with socket.socket(socket.AF_UNIX) as listener:
        listener.bind('test.sock')
        listener.listen(8)
        assert listener.fileno() == 3, 'run directly with no inherited descriptors'
        worker = subprocess.Popen([launcher], pass_fds=(3,))
        try:
            assert not request(Path('invalid.png'))
            assert not request(Path('deep.png'))
            assert not request(Path('PNG32.png'), b'?')
            with concurrent.futures.ThreadPoolExecutor(4) as pool:
                paths = list(expected) * 8
                assert list(pool.map(request, paths)) == [expected[path] for path in paths]
        finally:
            worker.terminate()
            worker.wait(timeout=5)


if __name__ == '__main__':
    service, standalone = (Path(arg).resolve() for arg in sys.argv[1:])
    with tempfile.TemporaryDirectory() as directory:
        os.chdir(directory)
        check(service, standalone)
