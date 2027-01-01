"""Pinned upstream patches that connect ONVIF pan and tilt to the optional motor module."""
from common import HERE,require
import re
import shutil

MOVES=('get_presets','goto_preset','continuous_move','relative_move','absolute_move','stop','get_status')
# Template lines that replace "ptz=0" while the motor module answers on this boot.
SETTINGS=('ptz=1','min_step_x=-1','max_step_x=1','min_step_y=-1','max_step_y=1')


def patch_ptz(source):
    def change(name,old,new,count=1):
        p=source/name;s=p.read_text();require(s.count(old)==count,'ONVIF pan and tilt patch mismatch: '+name)
        p.write_text(s.replace(old,new))
    # Upstream runs shell commands for every move. None may be reachable from a request.
    change('ptz_service.c','extern service_context_t service_ctx;',
           '#undef system\n#define system(command) ((void)(command),-1)\nextern service_context_t service_ctx;')
    change('onvif_simple_server.c','#include "eufy_onvif_guard.h"\n','#include "eufy_onvif_guard.h"\n#include "eufy_onvif_ptz.h"\n')
    for name in MOVES:change('onvif_simple_server.c',f'                ptz_{name}();',f'                eufy_ptz_{name}();')
    shutil.copyfile(HERE/'assets/onvif_ptz.h',source/'eufy_onvif_ptz.h')
    # Advertise only what is implemented: no field-of-view space, home position or zoom.
    folder=source/'ptz_service_files';removed=0
    for p in sorted(folder.glob('*_nozoom.xml')):
        s=p.read_text()
        s,n=re.subn(r'[ \t]*<tt:RelativePanTiltTranslationSpace>\s*<tt:URI>[^<]*/TranslationSpaceFov</tt:URI>.*?</tt:RelativePanTiltTranslationSpace>\n','',s,flags=re.S)
        removed+=n;p.write_text(s.replace('<tt:HomeSupported>true</tt:HomeSupported>','<tt:HomeSupported>false</tt:HomeSupported>'))
    require(removed==3,'ONVIF pan and tilt template inventory mismatch')
    change('ptz_service_files/GetPresets_2.xml','                    <tt:Zoom x="%Z%"/>\n','')
    change('ptz_service_files/GetServiceCapabilities.xml','MoveStatus="%MOVE_STATUS%" StatusPosition="%STATUS_POSITION%"','MoveStatus="true" StatusPosition="true"')
