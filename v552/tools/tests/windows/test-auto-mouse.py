"""Run actual capture/gyro entrypoints with OS fakes; never touch the desktop cursor."""
from pathlib import Path
import os,re,subprocess,tempfile
root=Path(__file__).resolve().parents[3]
source=(root/'runtime/src/platform_win.cpp').read_text()
assert 'w == VK_F1' in source and 'vk == VK_F1' in source
assert not re.search(r'\bg_mouse_lock\b',source)
functions=[]
for name in ['mouse_set_capture','mouse_refresh_capture','read_mouse_gyro','read_mouse_gyro_states']:
 match=re.search(r'(?:static )?(?:void|bool|unsigned) '+name+r'\(.*?\n\}',source,re.S)
 assert match,name
 functions.append(match.group())
code=r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <mutex>
'''+f'#include "{root}/runtime/src/mouse_auto_capture.h"\n#include "{root}/runtime/src/mouse_pointer_fallback.h"\n#include "{root}/runtime/src/pc_input_bindings.h"\n'+r'''
using nx::plat::MouseAutoCapture;
using HWND=void*;
constexpr bool FALSE=false,TRUE=true;
HWND g_window=reinterpret_cast<HWND>(1),foreground=g_window;
bool iconic=false,enabled=true,gyro=false,native_motion=true,geometry=true,pro_focus=false;
bool g_mouse_have_last=false;
int cursor_balance=0,recenters=0;
std::atomic<bool>g_mouse_capture{false};std::atomic<int32_t>g_mouse_dx{0},g_mouse_dy{0};
uint64_t g_camera_update=0,g_camera_mouse_time=0;
double g_camera_mouse_x=0,g_camera_mouse_y=0;
MouseAutoCapture g_mouse_auto;
nx::plat::MousePointerFallback g_mouse_pointer_fallback;
struct Clip{bool owned=false;bool update(HWND w){owned=w&&w==foreground&&!iconic&&geometry;return owned;}void release(){owned=false;}}g_mouse_clip;
namespace nx::display {struct State{std::atomic<bool>panel_open{false};};State& settings(){static State s;return s;}}
struct MouseGyroSample{int origin;};
struct Motion{
 bool captured=false;
 void capture(bool value,uint64_t){captured=value;}
 MouseGyroSample sample(unsigned,uint64_t){return {1};}
 unsigned samples(unsigned,uint64_t,MouseGyroSample* out,unsigned capacity){if(!capacity)return 0;*out={1};return 1;}
}g_mouse_motion;
std::mutex g_mouse_motion_mutex;
uint64_t monotonic_ns(){static uint64_t n=0;return ++n;}
HWND GetForegroundWindow(){return foreground;}bool IsIconic(HWND){return iconic;}
bool mouse_on(){return enabled;}bool mouse_gyro_on(){return enabled&&gyro;}
void set_switch_pro_focus(bool value){pro_focus=value;}
void ShowCursor(bool show){cursor_balance+=show?1:-1;}
void mouse_recenter(HWND){++recenters;}
bool trace_mouse_input(){return false;}
void log(const char*, const char*){}
bool switch_pro_motion_selected(){return native_motion;}
unsigned read_switch_pro_motion(unsigned,MouseGyroSample* out,unsigned capacity){if(!capacity||!pro_focus)return 0;*out={2};return 1;}
'''+ '\n'.join(functions)+r'''
int main(){
 auto refresh=[](){mouse_refresh_capture();};
 refresh();assert(!g_mouse_capture&&!g_mouse_clip.owned&&cursor_balance==0);
 g_mouse_auto.focused=true;refresh();assert(g_mouse_capture&&g_mouse_clip.owned&&cursor_balance==-1);
 for(int i=0;i<1000;++i)refresh();assert(cursor_balance==-1&&recenters==1);
 assert(pro_focus);MouseGyroSample sample{};
 assert(read_mouse_gyro(0,sample)&&sample.origin==2);
 assert(read_mouse_gyro_states(0,&sample,1)==1&&sample.origin==2);
 gyro=true;refresh();assert(!pro_focus&&read_mouse_gyro(0,sample)&&sample.origin==1);
 assert(read_mouse_gyro_states(0,&sample,1)==1&&sample.origin==1);
 nx::display::settings().panel_open=true;refresh();assert(!g_mouse_capture&&!pro_focus&&cursor_balance==0);
 assert(!read_mouse_gyro(0,sample)&&read_mouse_gyro_states(0,&sample,1)==0);
 nx::display::settings().panel_open=false;refresh();assert(g_mouse_capture&&cursor_balance==-1);
 g_mouse_auto.focused=false;refresh();assert(!g_mouse_capture&&!pro_focus); // foreground may lag focus message
 foreground=nullptr;refresh();assert(!g_mouse_capture);
 g_mouse_auto.focused=true;foreground=g_window;refresh();assert(g_mouse_capture);
 g_mouse_auto.suspend();g_mouse_auto.suspend();refresh();assert(!g_mouse_capture);
 g_mouse_auto.resume();refresh();assert(!g_mouse_capture);
 g_mouse_auto.resume();refresh();assert(g_mouse_capture);
 g_mouse_auto.resume();assert(g_mouse_auto.suspended==0);
 iconic=true;refresh();assert(!g_mouse_capture);iconic=false;refresh();assert(g_mouse_capture);
 geometry=false;refresh();assert(!g_mouse_capture);geometry=true;refresh();assert(g_mouse_capture);
 enabled=false;refresh();assert(!g_mouse_capture);enabled=true;refresh();assert(g_mouse_capture);
 g_mouse_dx=100;g_mouse_dy=-100;g_camera_mouse_x=40;g_camera_mouse_y=-80;
 assert(g_mouse_pointer_fallback.pointer(16,8,monotonic_ns()));
 foreground=nullptr;refresh();assert(!g_mouse_capture&&g_mouse_dx==0&&g_mouse_dy==0);
 assert(g_camera_mouse_x==0&&g_camera_mouse_y==0);
 foreground=g_window;refresh();assert(g_mouse_capture&&g_mouse_dx==0&&g_mouse_dy==0);
 int32_t dx=0,dy=0;
 assert(!g_mouse_pointer_fallback.take(dx,dy));
 assert(g_mouse_pointer_fallback.pointer(8,-3,100'000'000));
 assert(g_mouse_pointer_fallback.pointer(1,7,102'000'000));
 assert(g_mouse_pointer_fallback.take(dx,dy)&&dx==9&&dy==4);
 assert(g_mouse_pointer_fallback.pointer(7,1,103'000'000));
 g_mouse_pointer_fallback.relative(104'000'000);
 assert(!g_mouse_pointer_fallback.take(dx,dy));
 assert(!g_mouse_pointer_fallback.pointer(7,1,105'000'000));
 assert(g_mouse_pointer_fallback.pointer(-5,3,130'000'000));
 assert(g_mouse_pointer_fallback.take(dx,dy)&&dx==-5&&dy==3);
 g_mouse_auto.closing=true;refresh();assert(!g_mouse_capture&&cursor_balance==0);
 nx::plat::PcKeyBinding keys;assert(keys.parse("112")&&keys.pressed([](int key){return key==112;}));
 assert(!keys.parse("114")&&!keys.parse("122"));
 std::cout<<"PASS capture and gyro entrypoints, cursor fallback, raw-event deduplication, and F1 settings\n";
}
'''
with tempfile.TemporaryDirectory(prefix='sp2-auto-mouse-') as temporary:
 work=Path(temporary);(work/'test.cpp').write_text(code)
 executable=work/('test.exe' if os.name=='nt' else 'test')
 link=['-static'] if os.name=='nt' else ['-fsanitize=address,undefined']
 subprocess.run([os.environ.get('CXX','g++'),'-std=c++20','-O1',*link,str(work/'test.cpp'),'-o',str(executable)],check=True)
 subprocess.run([str(executable)],check=True)
