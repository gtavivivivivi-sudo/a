#!/usr/bin/env bash
# 0087: publish an empty IOAcceleratorES (from ry-diffusion/Bergamota 0122, ios-topaz 0138, MIT).
# Without it QuartzCore polls for the class 300 x 100 ms at every backboardd start.
# Off with boot-arg qemuvm_accel=0. Runs with the XNU tree as the current directory.
set -euo pipefail
python3 - <<'P'
p = 'iokit/Kernel/arm/QemuVMFramebuffer.cpp'
s = open(p).read()
mark = 'OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);\n'
assert mark in s, '0087: anchor missing'
s = s.replace(mark, mark + '''
class IOAcceleratorES : public IOService {
\tOSDeclareDefaultStructors(IOAcceleratorES);
};
OSDefineMetaClassAndStructors(IOAcceleratorES, IOService);
''', 1)
at = s.index('\tregisterService();', s.index('AppleCLCD::start(IOService *provider)'))
s = s[:at] + '''\tuint32_t accelOn = 1;
\t(void)PE_parse_boot_argn("qemuvm_accel", &accelOn, sizeof(accelOn));
\tIOAcceleratorES *accel = accelOn ? OSTypeAlloc(IOAcceleratorES) : NULL;
\tif (accel != NULL && accel->init()) {
\t\taccel->setName("sgx");
\t\tif (accel->attach(this)) {
\t\t\taccel->registerService();
\t\t\tIOLog("QEMUVM FB: empty IOAcceleratorES published\\n");
\t\t}
\t}
\tOSSafeReleaseNULL(accel);
''' + s[at:]
open(p, 'w').write(s)
P
