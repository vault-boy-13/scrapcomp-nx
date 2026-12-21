"""Prepare the game-specific Switch hooks inside the ignored build directory."""
from pathlib import Path as P
import subprocess
import sys
import os
from scene_catalog import generate
from switch_identity import generate as identity

B = P(sys.argv[1])
C = P(sys.argv[2])
dkp = P(os.environ['DEVKITPRO'])
B.mkdir(parents=True,exist_ok=True)
generate(P('.'), B, P('config/scrapland/scene_overrides.json'))
identity(P('.'), B, dkp/'tools/bin/nacptool.exe')


def save(path, text):
    content=text.encode()
    if not path.exists() or path.read_bytes()!=content:
        path.write_bytes(content)


def sub(before, after):
    global s
    if s.count(before)!=1:
        raise ValueError('Unexpected guest code at '+before[:60])
    s=s.replace(before,after)


# Reuse the game's fixed-function GLSL and the normal deko conversion.
# Keep the original program library intact for direct comparison.
import ast,re
sys.path.insert(0,str(P("tools").resolve()))
from prepare_deko_replay import deko_shader
gl=P("runtime/xboxrecomp/src/nv2a_gl/gl_vsh.c").read_text()
def strings(section):
 return ''.join(ast.literal_eval(x) for x in re.findall(r'^\s*("(?:[^"\\]|\\.)*")',section,re.M))
snap=strings(gl.split('#define NV2A_SNAP_VK_GLSL',1)[1].split('/*',1)[0])
pre=gl.split('static const char s_vk_prelude[] =',1)[1].split('int nv2a_shader_vk;',1)[0]
left,right=pre.split('NV2A_SNAP_VK_GLSL')
light,body=gl.split('const char *nv2a_gl_vsh_lighting(void)',1)[1].split('const char *nv2a_gl_vsh_fixed(void)')
body=body.split('static const char body[] =',1)[1].split('return nv2a_shader_vk',1)[0]
src=strings(left)+snap+strings(right)+strings(light)+strings(body).split('\n',1)[1]
assert src.count('void main()')==1 and 'vec2 nv2a_snap' in src and 'NV2A_FFP_LIGHTING' in src
bins=''
for key,code in [('world',deko_shader(src,'vert')),('zonly',P('src/platform/switch/nv2a_depth.vert').read_text())]:
 expr='w > 0.0 ? clamp(z, 0.0, w) : z'
 assert code.count(expr)==1
 # Preserve the homogeneous plane until the rasterizer (depthClampEnable).
 shader=B/(key+'.vert')
 save(shader,code.replace(expr,'z'))
 out=B/(key+'.dksh')
 subprocess.run(['rtk','proxy',str(dkp/'tools/bin/uam.exe'),'-s','vert','-o',str(out),str(shader)],check=True)
 assert out.read_bytes()[:4]==b'DKSH'
 bins+='static const unsigned char '+key+'_bin[]={'+','.join(map(str,out.read_bytes()))+'};\n'

save(B/'profile_shaders.inc',bins)
s=(B/'recomp_0042_guest.c').read_text()

sub('void sub_001E1A40(void)\n{','''extern unsigned panel_shadows(void);
unsigned shadow_stats[12]; // mode, considered, disabled, native rejects, radius rejects, kept, buckets
void sub_001E1A40(void)
{''')
sub('loc_001E1A53: ;\n    eax = MEM32(0x3DD9BC);','''loc_001E1A53: ;
    eax = MEM32(0x3DD9BC);
    unsigned quality=panel_shadows();
    shadow_stats[0]=quality;
    if(eax){
        ++shadow_stats[1];
        if(!quality){
            ++shadow_stats[2];
            eax=0;
        }
    }''')
sub('    if ((_fca > _fcb)) goto loc_001E245A;', '''    if (_fca > _fcb) { ++shadow_stats[3]; goto loc_001E245A; }
    // Squared distance between the transformed caster center and camera.
    // Unknown distances and original quality always follow engine behavior.
    unsigned bucket=(_fca>750.f*750.f)+(_fca>1500.f*1500.f)+(_fca>2250.f*2250.f)
                   +(_fca>3000.f*3000.f)+(_fca>4500.f*4500.f);
    ++shadow_stats[6+bucket];
    if((quality==1 && bucket>=2)||(quality==2 && bucket>=4)){
        ++shadow_stats[4];
        goto loc_001E245A;
    }
    ++shadow_stats[5];''')

save(B/'profile_42.c',s)
s=(C/'recomp_0043.c').read_text()
sub('#include <math.h>', '#include <math.h>\n#include "scene_runtime.h"')
sub('loc_001E7CF0: ;','''loc_001E7CF0: ;
    if(MEM32(esp)==0x1eaef2)scene_frame(ecx);''')
sub('loc_001E9880: ;','''loc_001E9880: ;
    if(ecx==scene_owner)scene_reset();''')
sub('loc_001E9A40: ;','''loc_001E9A40: ;
    scene_reset();''')
sub('loc_001E7D98: ;','''loc_001E7D98: ;
    if(scene_portal(MEM32(esp+0x10),esi,MEM32(esi)))goto loc_001E7DA5;''')
sub('loc_001E7CC4: ;','''loc_001E7CC4: ;
    if(scene_surface(edi,esi))goto loc_001E7CCD;''')
save(B/'profile_43.c',s)
s=(C/'recomp_0044.c').read_text()
sub('loc_001FF135: ;','loc_001FF135: ;\n    ++scene_model_depth;')
sub('loc_001FF161: ;','loc_001FF161: ;\n    if(scene_model_depth)--scene_model_depth;')
sub('#include "recomp_funcs.h"','#include "recomp_funcs.h"\nRECOMP_TLS unsigned scene_model_depth;')
save(B/'profile_44.c',s)
s=(C/'recomp_0045.c').read_text()
sub('#include "recomp_funcs.h"','#include "recomp_funcs.h"\nextern RECOMP_TLS unsigned scene_model_depth;\nextern int scene_skip_model(unsigned);')
sub('loc_0020E100: ;','''loc_0020E100: ;
    if(scene_model_depth==1 && scene_skip_model(ebp))goto loc_0020EB75;''')
save(B/'profile_45.c',s)
