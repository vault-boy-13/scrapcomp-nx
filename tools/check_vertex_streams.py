"""Verify the Switch build copies and exercise their buffer lifetime rules."""
from pathlib import Path
import random

BUILD = Path(__file__).resolve().parents[1] / 'build/switch-game'


def check_sequential(text, capacity, original, stride, name, append):
    assert text.count(f'if (scrap_streaming) _fbs = (int32_t)scrap_{name}_capacity;') == 1
    assert f'if (CMP_LE(_fas, _fbs)) goto loc_{append};' in text
    size = 'STREAM_STRIDE' if stride == 32 else str(stride)
    assert f'PUSH32(esp, scrap_{name}_capacity * {size});' in text
    retry = 'STREAM_SMALL' if stride == 32 else str(original)
    assert f'scrap_{name}_capacity = {retry};' in text
    assert f'goto {name}_retry;' in text
    rng = random.Random(stride)
    for physical in (original, capacity):
        cursor = 0
        busy_end = 0
        for i in range(100000):
            limit = physical if i // 257 % 2 else original
            count = rng.randint(1, original - 1)
            if cursor + count > limit:
                # The original blocking lock retires all prior reads.
                cursor = busy_end = 0
            assert busy_end <= cursor
            cursor += count
            assert cursor * stride <= physical * stride
            assert cursor <= 65536
            busy_end = cursor


def check_rotation(text):
    assert text.count('if (spare_vb) { eax = spare_vb; spare_vb = 0; goto') == 2
    assert text.count('MEM32(0x438FEC) = spare_vb;') == 1
    assert text.count('goto stream_retry;') == 2
    assert 'scrap_vb_rotate && scrap_stream_capacity == STREAM_LARGE' in text
    assert 'loc_00241EB5: ;\n    PUSH32(esp, 0);\n    PUSH32(esp, edx);' in text
    assert 'loc_00241ED0: ;\n    PUSH32(esp, esi);\n    PUSH32(esp, 0x20);' in text
    rng = random.Random(241)
    for capacity, spare in [(4096, None), (32768, None), (32768, 1)]:
        busy = [0, 0]
        active = cursor = rotations = 0
        for i in range(50000):
            count = rng.randint(1, 4095)
            if cursor + count > capacity:
                if spare is not None and (i//211)%2:
                    spare, active = active, spare
                    rotations += 1
                # XDK blocking lock on the chosen resource, even after switching.
                busy[active] = cursor = 0
            assert active != spare and cursor >= busy[active]
            cursor += count
            assert cursor <= capacity
            busy[active] = cursor
        assert (rotations > 1) == (spare is not None)


def check_pages(text):
    assert 'PUSH32(esp, 0x1C000 * scrap_pages);' in text
    assert 'scrap_pages = 1; goto page_retry;' in text
    assert text.count('eax += page * 0x1C000;') == 2
    assert 'PUSH32(esp, esi + page * 4096);' in text
    assert 'PUSH32(esp, (page && first_lock) ? 0x20 : eax);' in text
    assert 'if (page) MEM32(MEM32(0x2B5AD8) + 0x1C) = 0;' in text
    for pages in (1, 4):
        busy = set()
        next_page = 0
        for i in range(10000):
            rotate = pages == 4 and i // 19 % 2
            if not rotate:
                next_page = 0
            page = next_page
            for lock in range(i % 3):
                if not page or lock:
                    busy.clear()
                if not lock and rotate:
                    next_page = (page + 1) & 3
                assert page not in busy
                busy.add(page)
                for index in (0, 1, 4095):
                    address = page * 0x1C000 + index * 28
                    assert address == (page * 4096 + index) * 28
                    assert address + 28 <= pages * 0x1C000


if __name__ == '__main__':
    unit = (BUILD / 'recomp_0050_skinning.c').read_text(encoding='utf-8')
    check_sequential(unit, 32768, 4096, 32, 'stream', '00241ED0')
    check_rotation(unit)
    check_sequential(unit, 16384, 2048, 28, 'fx', '00242DB0')
    check_pages((BUILD / 'recomp_0048_pages.c').read_text(encoding='utf-8'))
    print('Generated hooks, capacity fallback model and page lifetime checks passed')
