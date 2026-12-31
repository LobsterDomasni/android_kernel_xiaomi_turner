# Turner Global17 scheduler comparison

Offline only. Excluded from the module build and packaging. Do not load this module.
MiCode Xiaomi_Kernel_OpenSource shuntian-x-oss at 9e766bdbc268e14a80c875f3c492632e19ec395b.
Adapted drivers/mihw/mi_sched, drivers/mihw/include/mi_module.h and include/linux headers.

This reproduces the observed code paths, including the firmware assumptions about CPU indices,
signed UID indexing and task lifetime. No runtime safety guarantees. Fields labelled unknown
or unverified are layout placeholders. Three exported type signatures still differ. Keep
the original provider until real type definitions are available and all consumers are validated.
See docs/turner-locking44.md for the isolated build and comparison commands.
