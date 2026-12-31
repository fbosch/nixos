"""Run on rvn-pc with the built gpu-thumbnailer.service ExecStart path as argv[1]."""

import concurrent.futures
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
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
        client.settimeout(2)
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
    generate('ffmpeg', '-loglevel', 'error', '-filter_threads', '1', '-f', 'lavfi', '-i', 'testsrc2=s=3840x2160:r=2',
             '-frames:v', '4', '-c:v', 'hevc_nvenc', '-bf', '0', 'clip.mp4')
    generate('magick', 'original.jpg', '-resize', '1920x1080!', 'landscape.png')
    generate('avifenc', '-s', '10', '-j', '2', '-y', '420', '-d', '8', 'landscape.png', 'still.avif')
    for codec, output in [('h264_nvenc', 'h264.mp4'), ('av1_nvenc', 'av1.mp4'),
                          ('libvpx-vp9', 'vp9.webm')]:
        generate('ffmpeg', '-loglevel', 'error', '-filter_threads', '1',
                 '-f', 'lavfi', '-i', 'testsrc2=s=1280x720:r=2',
                 '-frames:v', '4', '-threads', '2', '-c:v', codec, output)
    generate('ffmpeg', '-loglevel', 'error', '-i', 'clip.mp4', '-c', 'copy', 'clip.mkv')
    video = ('clip.mp4', b'T', (256, 144))
    cases = [('upright.jpg', b'J', (192, 256)), ('original.jpg', b'J', None),
             ('rotated.jpg', b'J', None), video, ('original.jpg', b'?', None)]
    switches = [('portrait.heic', b'H', (192, 256)), ('still.avif', b'A', (256, 144)),
                ('h264.mp4', b'T', (256, 144)), ('av1.mp4', b'T', (256, 144)),
                ('vp9.webm', b'M', (256, 144)), ('clip.mkv', b'M', (256, 144))]
    # Keep the real user's socket and thumbnail cache out of this test.
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as listener:
        listener.bind('test.sock')
        listener.listen(8)
        assert listener.fileno() == 3, 'run directly with no inherited descriptors'
        cache = Path.cwd() / 'cuda-cache'
        cache.mkdir(mode=0o700)
        worker = subprocess.Popen(
            [launcher], pass_fds=(3,), env={**os.environ, 'CACHE_DIRECTORY': str(cache)}
        )
        try:
            # Cold JIT must not delay the first response beyond Nemo's deadline.
            initial = request(video)
            # The wire protocol has no readiness event. The high-contrast test
            # pattern distinguishes Lanczos from the CPU bilinear fallback.
            deadline = time.monotonic() + 25
            while (scaled := request(video)) == initial:
                assert time.monotonic() < deadline, 'CUDA scaling did not become active'
                time.sleep(0.25)
            error = sum(abs(a - b) for a, b in zip(initial[4:], scaled[4:], strict=True))
            assert error / (len(initial) - 4) < 6
            expected = list(map(request, cases))
            with concurrent.futures.ThreadPoolExecutor(4) as pool:
                assert list(pool.map(request, cases * 4)) == expected * 4
                # A one-off format mismatch must not evict the warm decoder.
                request(('still.avif', b'A', None))
                assert request(video) == scaled
                for path, tag, dimensions in switches:
                    request((path, tag, None))
                    case = (path, tag, dimensions)
                    reference = request(case)
                    assert list(pool.map(request, [case] * 4)) == [reference] * 4
        finally:
            worker.terminate()
            worker.wait(timeout=5)


if __name__ == '__main__':
    launcher = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as directory:
        os.chdir(directory)
        main(launcher)
