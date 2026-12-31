"""Run on rvn-pc with the built gpu-thumbnailer.service ExecStart path as argv[1]."""

import concurrent.futures
import os
import socket
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def generate(*args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)


def embed_preview(source, output, orientation):
    # Little-endian TIFF: IFD0 orientation, then IFD1 JPEG compression, offset and size.
    preview = Path('preview.jpg').read_bytes()
    payload = b'Exif\0\0II' + struct.pack('<HIHHHIIIH', 42, 8, 1, 274, 3, 1, orientation, 26, 3)
    for tag in [(259, 3, 1, 6), (513, 4, 1, 68), (514, 4, 1, len(preview))]:
        payload += struct.pack('<HHII', *tag)
    payload += bytes(4) + preview
    jpeg = source.read_bytes()
    output.write_bytes(jpeg[:2] + b'\xff\xe1' + struct.pack('>H', len(payload) + 2) + payload + jpeg[2:])


def request(case):
    path, tag, dimensions = case
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client, open(path, 'rb') as image:
        client.settimeout(3)
        client.connect('test.sock')
        socket.send_fds(client, [tag], [image.fileno()])
        reply = client.recv(256 * 256 * 3 + 5)
    if dimensions is None:
        assert not reply, path
    else:
        assert reply[:4] == struct.pack('>HH', *dimensions), path
        assert len(reply) == 4 + dimensions[0] * dimensions[1] * 3, path
    return reply


def main(launcher):
    generate('magick', '-size', '768x1024', 'gradient:red-blue', 'original.jpg')
    generate('magick', 'original.jpg', '-resize', '384x512', 'preview.jpg')
    embed_preview(Path('original.jpg'), Path('upright.jpg'), 1)
    embed_preview(Path('original.jpg'), Path('rotated.jpg'), 6)
    generate('magick', 'original.jpg', '-resize', '3072x4096', 'portrait.png')
    generate('heif-enc', '-q', '70', '-p', 'preset=ultrafast', 'portrait.png', '-o', 'portrait.heic')
    generate('ffmpeg', '-loglevel', 'error', '-f', 'lavfi', '-i', 'testsrc2=s=3840x2160:r=2',
             '-frames:v', '4', '-c:v', 'hevc_nvenc', '-bf', '0', 'clip.mp4')
    cases = [('upright.jpg', b'J', (192, 256)), ('original.jpg', b'J', None),
             ('rotated.jpg', b'J', None), ('portrait.heic', b'H', (192, 256)),
             ('clip.mp4', b'T', (256, 144)), ('original.jpg', b'?', None)]
    # Keep the real user's socket and thumbnail cache out of this test.
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener:
        listener.bind('test.sock')
        listener.listen(8)
        assert listener.fileno() == 3, 'run directly with no inherited descriptors'
        worker = subprocess.Popen([launcher], pass_fds=(3,))
        try:
            expected = list(map(request, cases))
            with concurrent.futures.ThreadPoolExecutor(4) as pool:
                assert list(pool.map(request, cases * 4)) == expected * 4
        finally:
            worker.terminate()
            worker.wait(timeout=5)


if __name__ == '__main__':
    launcher = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as directory:
        os.chdir(directory)
        main(launcher)
