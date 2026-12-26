#!/usr/bin/env python3
"""Build the ModSync Motion Mirror AArch32 Forge NRO (adapted from mhgu-seikret/build_local.py)."""
import hashlib, json, os, shutil, struct, subprocess
from pathlib import Path
from elftools.elf.elffile import ELFFile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
def _tool(env_name, exe_name, local_fallback):
    if os.environ.get(env_name):
        return os.environ[env_name]
    p = os.path.expanduser(local_fallback)
    if os.path.exists(p):
        return p
    return shutil.which(exe_name) or p

CC = _tool('ARM_CC', 'arm-none-eabi-gcc', '~/.local/opt/arm-none-eabi-15.2/usr/bin/arm-none-eabi-gcc')
LD = _tool('ARM_LD', 'arm-none-eabi-ld', '~/.local/opt/arm-none-eabi-15.2/usr/bin/arm-none-eabi-ld')
FLAGS = [
    '-mcpu=cortex-a9', '-marm', '-mfloat-abi=softfp', '-mfpu=neon-vfpv3',
    '-O2', '-ffreestanding', '-fPIC', '-fvisibility=hidden',
    '-fno-stack-protector', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
    '-fno-builtin', '-Wall', '-Wextra', '-Wno-missing-field-initializers',
    '-Wno-unused-function', '-I', str(ROOT),
]

EXPECTED_IMPORTS = {
    'forge_mem_getMainTextAddr', 'forge_log', 'forge_hook_create',
    '_ZN2nn6socket6SocketEiii', '_ZN2nn6socket5CloseEi', '_ZN2nn6socket4BindEiPK8sockaddrj',
    '_ZN2nn6socket6SendToEiPKvjiPK8sockaddrj', '_ZN2nn6socket8RecvFromEiPvjiP8sockaddrPj',
}

def main():
    obj = HERE / 'mirror.c.o'
    print('cc mirror.c')
    subprocess.run([CC, *FLAGS, '-c', str(HERE / 'mirror.c'), '-o', str(obj)], cwd=HERE, check=True)
    elf = HERE / 'mirror.elf'
    print('ld')
    subprocess.run([LD, '-m', 'armelf', '-shared', '--hash-style=sysv', '--build-id=none',
                    '-T', str(HERE / 'plugin.ld'), '-o', str(elf), str(obj),
                    '-Bsymbolic', '--version-script=' + str(HERE / 'exports.map')], check=True)
    with elf.open('rb') as f:
        e = ELFFile(f)
        symbols = {s.name: s['st_value'] for s in e.get_section_by_name('.symtab').iter_symbols()}
        ro = symbols['__ro_start']; data = symbols['__data_start']; end = symbols['__data_end']
        bss_end = symbols['__bss_end']; image = (end + 0xfff) & ~0xfff
        raw = bytearray(image)
        for s in e.iter_segments():
            if s['p_type'] == 'PT_LOAD':
                a = s['p_vaddr']; raw[a:a + s['p_filesz']] = s.data()
        struct.pack_into('<4sIII', raw, 0x10, b'NRO0', 0, image, 0)
        struct.pack_into('<6I', raw, 0x20, 0, ro, ro, data - ro, data, image - data)
        struct.pack_into('<I', raw, 0x38, max(0, bss_end - image))
        raw[0x40:0x60] = hashlib.sha256(elf.read_bytes()).digest()
        imports = sorted(s.name for s in e.get_section_by_name('.dynsym').iter_symbols()
                         if s['st_shndx'] == 'SHN_UNDEF' and s.name)
        print('imports', imports)
        extra = sorted(set(imports) - EXPECTED_IMPORTS)
        missing = sorted(EXPECTED_IMPORTS - set(imports))
        if extra:
            print('UNEXPECTED IMPORTS:', extra)
        if missing:
            print('missing expected imports:', missing)
        for s in e.iter_sections():
            if s['sh_type'] == 'SHT_REL':
                bad = [r['r_info_type'] for r in s.iter_relocations() if r['r_info_type'] not in {2, 21, 22, 23}]
                if bad:
                    print('unexpected relocations', s.name, sorted(set(bad)))
        assert struct.unpack_from('<I', raw, 4)[0] == symbols['__mod0'], 'mod0 pointer'
        assert raw[symbols['__mod0']:symbols['__mod0'] + 4] == b'MOD0', 'MOD0 magic'
        out = HERE / 'modsync_mirror.nro'
        out.write_bytes(raw)
        details = {'format': 'AArch32 Forge NRO', 'size': len(raw),
                   'sha256': hashlib.sha256(raw).hexdigest(), 'imports': imports,
                   'segments': {'text': [0, ro], 'ro': [ro, data - ro], 'data': [data, image - data]},
                   'bss': max(0, bss_end - image)}
        (HERE / 'build.json').write_text(json.dumps(details, indent=2) + '\n', encoding='utf-8')
        print(json.dumps({k: v for k, v in details.items() if k != 'imports'}))
        print('wrote', out)

if __name__ == '__main__':
    main()
