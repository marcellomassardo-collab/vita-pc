#!/usr/bin/env python3
"""pack_setup.py OUT.bin SecondScreen.exe DRIVER_DIR SETTINGS.xml APP.vpk PLUGIN.suprx KERNEL.skprx

The files of the Second Screen setup in one block (put in SecondScreenSetup.exe as a resource):
  'VSSP', u32 count, then for each: u16 name length, name (UTF-8, '/' between folders), u32 size, the bytes.
Names: win/SecondScreen.exe, win/driver/<the driver's files>, win/vdd_settings.xml, vita/app/<the VPK's files>,
vita/tai/vitacompanion.suprx, vita/tai/vitacompanion_kernel.skprx.
"""
import os
import struct
import sys
import zipfile


def main(out, exe, driver, settings, vpk, plugin, kernel):
    files = [('win/SecondScreen.exe', open(exe, 'rb').read())]
    for n in sorted(os.listdir(driver)):
        if n.lower().endswith(('.inf', '.dll', '.cat')):
            files.append(('win/driver/' + n, open(os.path.join(driver, n), 'rb').read()))
    files.append(('win/vdd_settings.xml', open(settings, 'rb').read()))
    with zipfile.ZipFile(vpk) as z:
        for i in z.infolist():
            if not i.filename.endswith('/'):
                files.append(('vita/app/' + i.filename, z.read(i)))
    files.append(('vita/tai/vitacompanion.suprx', open(plugin, 'rb').read()))
    files.append(('vita/tai/vitacompanion_kernel.skprx', open(kernel, 'rb').read()))
    with open(out, 'wb') as f:
        f.write(b'VSSP' + struct.pack('<I', len(files)))
        for name, data in files:
            n = name.encode('utf-8')
            f.write(struct.pack('<H', len(n)) + n + struct.pack('<I', len(data)) + data)
    print('%d files, %d bytes' % (len(files), os.path.getsize(out)))


if __name__ == '__main__':
    if len(sys.argv) != 8:
        sys.exit(__doc__)
    main(*sys.argv[1:])
