"""Package title and icon from a local retail Xbox disc. Never copy artwork to src."""
import argparse
import tempfile
from pathlib import Path
import struct
import subprocess


def generate(root, out, nacptool):
    original = root / 'original'
    with (original / 'Default.xbe').open('rb') as exe:
        header = exe.read(0x11c)
        if header[:4] != b'XBEH':
            raise ValueError('Invalid XBE header')
        base, cert = struct.unpack_from('<I16xI', header, 0x104)
        # Certificate pointer is at 0x118, 20 bytes from the image base field.
        exe.seek(cert-base)
        _, _, game_id, raw = struct.unpack('<III80s', exe.read(92))
    title = raw.decode('utf-16-le').split('\0', 1)[0].strip()
    if game_id != 0x454c0001 or title.casefold() != 'scrapland':
        raise ValueError('Expected the original Xbox Scrapland certificate')
    image = original / 'UDATA' / f'{game_id:08x}' / 'TitleImage.xbx'
    xpr = image.read_bytes()
    magic, size, offset, _, start, _, fmt = struct.unpack_from('<4s6I', xpr)
    if (magic != b'XPR0' or size != len(xpr) or fmt >> 8 & 255 != 12
            or (fmt >> 20 & 255) != 0x77 or offset+start+8192 > size):
        raise ValueError('Expected the 128x128 DXT1 title image')
    # Xbox DXT1 blocks are already in DDS raster order. Supply a DDS header
    # to the local converter. No disc bytes are embedded in this tool.
    dds = bytearray(128)
    struct.pack_into('<4s6I', dds, 0, b'DDS ',124,0x81007,128,128,8192,0)
    struct.pack_into('<II4s', dds, 76, 32,4,b'DXT1')
    struct.pack_into('<I', dds, 108, 0x1000)
    out.mkdir(parents=True, exist_ok=True)
    icon = out / 'scrapcomp_switch.jpg'
    with tempfile.TemporaryDirectory(dir=out) as directory:
        source = Path(directory) / 'title.dds'
        source.write_bytes(bytes(dds)+xpr[offset+start:offset+start+8192])
        subprocess.run(['rtk','proxy','ffmpeg','-v','error','-y','-i',str(source),
                        '-frames:v','1','-vf','scale=256:256:flags=lanczos,format=yuvj420p',
                        '-q:v','2','-map_metadata','-1','-update','1',str(icon)],check=True)
    subprocess.run(['rtk','proxy',str(nacptool),'--create',title,'vault-boy-13',
                    '0.1.0',str(out / 'scrapcomp_switch.nacp')],check=True)


def verify(nro):
    with nro.open('rb') as f:
        f.seek(16)
        tag, end = struct.unpack('<4s4xI', f.read(12))
        f.seek(end)
        aset, version, io, size, no, ns = struct.unpack('<4sI4Q',f.read(40))
        if (tag,aset,version,ns) != (b'NRO0',b'ASET',0,16384):
            raise ValueError('Unexpected NRO assets')
        f.seek(end+io)
        jpg = f.read(size)
        if not jpg.startswith(b'\xff\xd8') or jpg != nro.with_suffix('.jpg').read_bytes():
            raise ValueError('Incorrect embedded artwork')
        f.seek(end+no)
        data = f.read(ns)
        if data != nro.with_suffix('.nacp').read_bytes():
            raise ValueError('Incorrect NACP')
        for i in range(16):
            entry = data[768*i:768*i+768]
            if i and not any(entry):
                continue
            if (entry[:512].split(b'\0')[0],entry[512:].split(b'\0')[0]) != (b'Scrapland',b'vault-boy-13'):
                raise ValueError('Incorrect title or author')
    print('Verified NRO title, author and icon',size)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('out',type=Path)
    parser.add_argument('nacptool',type=Path)
    args = parser.parse_args()
    generate(Path(__file__).resolve().parents[1],args.out,args.nacptool)
