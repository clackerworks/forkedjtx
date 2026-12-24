#if defined(__linux__) && defined(__i386__)
#define _FILE_OFFSET_BITS 64
#define _TIME_BITS 64
#endif
#include <hamlib/rig.h>

vfo_t hamlib_compat_get_tx_vfo(const RIG *rig) { return rig->state.tx_vfo; }
void hamlib_compat_set_tx_vfo(RIG *rig, vfo_t vfo) { rig->state.tx_vfo = vfo; }
vfo_t hamlib_compat_get_vfo_list(const RIG *rig) { return rig->state.vfo_list; }
ptt_type_t hamlib_compat_get_ptt_type(const RIG *rig) { return rig->state.pttport.type.ptt; }
