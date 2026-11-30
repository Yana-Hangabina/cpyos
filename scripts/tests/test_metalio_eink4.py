"""Exercise Metalio's real parsers and I2C sequence with small host-side MCU stubs."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SDK = ROOT / "freeink-sdk/libs/hardware"


class MetalioTest(unittest.TestCase):
    def test_input_power_and_rotation(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = pathlib.Path(directory)
            (tmp / "Arduino.h").write_text(r'''
#pragma once
#include <cstdint>
#include <vector>
#include <utility>
#include <climits>
#include <cmath>
#include <algorithm>
#define IRAM_ATTR
constexpr int INPUT_PULLUP=2, INPUT_PULLDOWN=4, ADC_11db=3, OUTPUT=1, LOW=0, HIGH=1, INPUT=0, FALLING=3,
             OUTPUT_OPEN_DRAIN=5;
inline int Serial=0;
inline int gpio0=HIGH;
inline int digitalRead(int pin) { return pin==0 ? gpio0 : HIGH; }
inline void analogSetAttenuation(int) {}
inline int analogRead(int) { return 4095; }
inline int analogReadMilliVolts(int) { return 3300; }
inline void (*touchIrq)(void*)=nullptr;
inline void* touchArg=nullptr;
inline void attachInterruptArg(int,void (*fn)(void*),void* arg,int) { touchIrq=fn; touchArg=arg; }
inline void detachInterrupt(int) {}
inline uint32_t clockMs=0;
inline std::vector<unsigned> waits;
inline std::vector<std::pair<int,int>> modes;
inline unsigned long millis() { return clockMs; }
inline void (*delayHook)(unsigned)=nullptr;
inline void delay(unsigned n) { clockMs+=n; waits.push_back(n); if(delayHook) delayHook(n); }
inline void delayMicroseconds(unsigned) {}
inline void pinMode(int pin,int mode) { modes.emplace_back(pin,mode); }
inline bool motorWentHigh=false;
inline void digitalWrite(int pin,int level) { if(pin==44 && level==HIGH) motorWentHigh=true; }
''')
            (tmp / "esp_rom_sys.h").write_text("#pragma once\ninline unsigned romLogs=0; inline void esp_rom_printf(const char*, ...) { ++romLogs; }\n")
            (tmp / "Wire.h").write_text(r'''
#pragma once
#include <array>
#include <vector>
#include <cassert>
struct MockWire {
  struct Transaction { unsigned address; std::vector<uint8_t> data; };
  std::vector<Transaction> transactions;
  std::vector<uint8_t> data;
  std::array<uint8_t,2> input{0xff,0xff};
  std::array<uint8_t,5> touch{};
  // Expander register file (0 = buttons, 2 = outputs, 4 = polarity, 6 = direction),
  // so the header's read-modify-write setOutput() sees what it latched before.
  std::array<uint16_t,8> regs{};
  uint8_t status=3, address=0, readReg=0;
  unsigned cursor=0;
  bool fail=false, beginOk=true;
  unsigned failWrites=0;
  bool begin(int sda,int scl,unsigned hz) { assert(sda==41 && scl==42 && hz==400000); return beginOk; }
  void setTimeOut(unsigned) {}
  void beginTransmission(uint8_t addr) { address=addr; data.clear(); }
  void write(uint8_t value) { data.push_back(value); }
  int endTransmission(bool=true) {
    transactions.push_back({address,data});
    if(failWrites) { --failWrites; return 1; }
    if(fail) return 1;
    if(address==0x20 && data.size()==3) regs[data[0]] = uint16_t(data[1] | (data[2]<<8));
    else if(address==0x20 && data.size()==1) readReg=data[0];
    return 0;
  }
  uint8_t requestFrom(uint8_t,uint8_t count,uint8_t) { cursor=0; return count; }
  void end() {}
  int available() { return 0; }
  uint8_t read() {
    if(address==0x15) return touch.at(cursor++);
    if(address!=0x20) return status;
    const uint16_t value = readReg==0 ? uint16_t(input[0] | (input[1]<<8)) : regs[readReg];
    return cursor++==0 ? uint8_t(value) : uint8_t(value>>8);
  }
};
inline MockWire Wire;
''')
            (tmp / "driver").mkdir()
            (tmp / "driver/gpio.h").write_text(r'''
#pragma once
#include <cassert>
using gpio_num_t=int;
constexpr int GPIO_NUM_44=44, GPIO_MODE_OUTPUT=1, ESP_OK=0;
inline int motorLevel=0;
inline bool failDirection=false;
inline int gpio_set_level(int pin,int level) { assert(pin==44); motorLevel=level; return ESP_OK; }
inline int gpio_set_direction(int,int) { return failDirection ? -1 : ESP_OK; }
inline bool motorHeld=false;
inline void gpio_hold_dis(int pin) { if(pin==44) motorHeld=false; }
inline void gpio_hold_en(int pin) { if(pin==44) { assert(motorLevel==0); motorHeld=true; } }
inline void gpio_sleep_sel_dis(int) {}
''')
            (tmp / "freertos").mkdir()
            (tmp / "freertos/FreeRTOS.h").write_text(r'''
#pragma once
#include <mutex>
using portMUX_TYPE=std::mutex;
#define portMUX_INITIALIZER_UNLOCKED {}
#define portENTER_CRITICAL(m) (m)->lock()
#define portEXIT_CRITICAL(m) (m)->unlock()
using QueueHandle_t=void*; using TaskHandle_t=void*;
constexpr int pdTRUE=1, pdPASS=1;
#define pdMS_TO_TICKS(x) (x)
''')
            (tmp / "freertos/queue.h").write_text(r'''
#pragma once
inline void* xQueueCreate(int,int) { return nullptr; }
inline int xQueueReceive(void*,void*,int) { return 0; }
inline int xQueueSend(void*,const void*,int) { return 0; }
inline void xQueueReset(void*) {}
''')
            (tmp / "freertos/task.h").write_text(r'''
#pragma once
inline int xTaskCreate(void (*)(void*),const char*,unsigned,void*,unsigned,void**) { return 0; }
inline int xTaskCreatePinnedToCore(void (*)(void*),const char*,unsigned,void*,int,void**,int) { return 0; }
inline void vTaskDelay(unsigned) {}
inline void vTaskDelete(void*) {}
''')
            (tmp / "esp_timer.h").write_text(r'''
#pragma once
#include <cstdint>
using esp_timer_handle_t=void*;
constexpr int ESP_TIMER_TASK=0;
struct esp_timer_create_args_t {
 void (*callback)(void*)=nullptr; void* arg=nullptr;
 int dispatch_method=0; const char* name=nullptr;
};
inline int64_t timerNow=0;
inline unsigned timerCreates=0, timerStarts=0;
inline uint64_t timeout=0;
inline bool failCreate=false, failStart=false;
inline void (*timerCallback)(void*)=nullptr;
inline int64_t esp_timer_get_time() { return timerNow; }
inline int esp_timer_create(const esp_timer_create_args_t* args, void** handle) {
 ++timerCreates;
 if (failCreate) return -1;
 timerCallback=args->callback; *handle=reinterpret_cast<void*>(1); return 0;
}
inline int esp_timer_stop(void*) { return 0; }
inline int esp_timer_start_once(void*,uint64_t us) {
 ++timerStarts; timeout=us; return failStart ? -1 : 0;
}
''')
            (tmp / "ArduinoJson.h").write_text("#pragma once\nclass JsonDocument {}; class JsonVariantConst {};\n")
            (tmp / "PersistableStore.h").write_text(r'''
#pragma once
#include <mutex>
template<class T> class PersistableStore {
 protected: mutable std::mutex storeMutex;
 public: static T& getInstance() { static T value; return value; }
};
''')
            # Compile the actual renderer transform, not a second implementation of it.
            renderer = (ROOT / "lib/GfxRenderer/GfxRenderer.cpp").read_text()
            start = renderer.index("void GfxRenderer::tapToLogical(")
            transform = renderer[start:renderer.index("\n}", start) + 2]
            source = r'''
#include <cassert>
#include <Cst816sInput.h>
#include <MetalioEInk4Board.h>
#include <InputManager.h>
#include "CrossPointSettings.h"
#include <algorithm>
#include <thread>
#include <type_traits>
uint8_t CrossPointSettings::defaultLanguageIndex() { return 0; }
template<class T,class=void> struct HasHapticSetting : std::false_type {};
template<class T> struct HasHapticSetting<T,std::void_t<decltype(std::declval<T>().hapticFeedbackLevel)>>
 : std::true_type {};
// UiViewport is used by GfxRenderer::tapToLogical() when the UI scale is not 100%.
struct UiViewport {
  int width=800, height=480;
  int toDesign(int value) const { return value; }
};
class GfxRenderer {
 public:
 enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };
 Orientation orientation=Portrait;
 int panelWidth=800, panelHeight=480;
 bool isUiSpace() const { return false; }
 UiViewport uiViewport() const { return {}; }
 void tapToLogical(float,float,int&,int&) const;
};
TRANSFORM
using Region=freeink::Cst816sRegion;
freeink::Cst816sFrame frame(unsigned x,unsigned y,unsigned count=1) {
 uint8_t b[]={static_cast<uint8_t>(count),static_cast<uint8_t>(x>>8),static_cast<uint8_t>(x),
              static_cast<uint8_t>(y>>8),static_cast<uint8_t>(y)};
 return freeink::decodeCst816s(b,5);
}
int main() {
 assert(frame(80,900).region==Region::Home);
 assert(frame(400,900).region==Region::Previous);
 assert(frame(240,900).region==Region::Next);
 assert(frame(79,900).region==Region::Invalid);
 assert(frame(480,0).region==Region::Invalid);
 assert(frame(0,800).region==Region::Invalid);
 assert(frame(0,0,2).region==Region::Invalid);
 assert(frame(0,0,0).region==Region::None);
 assert(freeink::decodeCst816s(nullptr,5).region==Region::Invalid);
 uint8_t shortFrame[4]={};
 assert(freeink::decodeCst816s(shortFrame,4).region==Region::Invalid);
 // Four corners through the actual firmware rotation method.
 GfxRenderer renderer;
 for (unsigned x : {0u,479u}) for (unsigned y : {0u,799u}) {
   auto p=frame(x,y); assert(p.region==Region::Screen);
   assert(p.x==y && p.y==479-x);
   const int expected[4][2]={{int(x),int(y)},{799-int(y),int(x)},
                            {479-int(x),799-int(y)},{int(y),479-int(x)}};
   for (int i=0;i<4;++i) {
     renderer.orientation=static_cast<GfxRenderer::Orientation>(i);
     int lx,ly;
     renderer.tapToLogical(float(p.x)/799,float(p.y)/479,lx,ly);
     assert(lx==expected[i][0] && ly==expected[i][1]);
   }
 }
 freeink::Cst816sContact contact;
 contact.update(Region::Home,100,700);
 contact.update(Region::None,200,700); assert(contact.homeTap && !contact.homeLong);
 contact.update(Region::None,210,700); assert(!contact.homeTap);
 contact.update(Region::Home,300,700);
 contact.update(Region::Home,1000,700); assert(contact.homeLong);
 contact.update(Region::Home,1100,700); assert(!contact.homeLong);
 contact.update(Region::None,1200,700); assert(!contact.homeTap);
 contact.update(Region::Home,1300,700);
 contact.update(Region::Invalid,1400,700);  // I2C error cancels without a click.
 contact.update(Region::None,1500,700); assert(!contact.homeTap);
 contact.update(Region::Screen,1600,700);
 contact.update(Region::Next,1700,700); assert(contact.region==Region::Invalid);
 contact.update(Region::Next,1800,700); assert(contact.region==Region::Invalid);
 contact.update(Region::None,1900,700);
 contact.update(Region::Home,UINT32_MAX-500,700);
 contact.update(Region::Home,200,700); assert(contact.homeLong);

 using namespace freeink::metalio;
 // The expander/amplifier/power-off helpers are what the firmware calls. The SDK's
 // InputManager host trace (freeink-sdk/libs/hardware/InputManager/test/host/
 // test_metalio.cpp) owns the deep retry/clearBus sequence; here we pin the
 // contract this tree depends on: safe levels latch before directions, the amp
 // stays off, and power-off toggles the key rather than holding it.
 Wire.transactions.clear(); waits.clear(); modes.clear(); Wire.regs[2]=0;
 motorWentHigh=false;
 motorHeld=true;
 assert(ensureBooted()); assert(!motorHeld);       // the motor pin is parked low
 assert((waits==std::vector<unsigned>{10,120}));   // rails settle, then touch reset
 bool dat3Read=false, motorPin=false;
 for (auto [pin,mode] : modes) {
   if (pin==2) dat3Read=true;                       // P0/P1 inputs biased high
   if (pin==VIBRATION_GPIO) { assert(mode==OUTPUT); motorPin=true; }
 }
 assert(dat3Read && motorPin);
 // Expander traffic is register-pointer reads (1 byte) plus 3-byte register writes.
 unsigned writes=0;
 for (auto& tx : Wire.transactions) {
   assert(tx.address==0x20);
   if (tx.data.size()!=3) continue;
   const uint8_t expect[] = {2, 6, 4};               // safe levels, directions, polarity
   assert(writes<3 ? tx.data[0]==expect[writes] : tx.data[0]==2);
   ++writes;
 }
 assert(writes>=5);
 assert(!(Wire.regs[2] & ((1u<<PIN_AMP_SELECT)|(1u<<PIN_AMP_ENABLE)))); // no amp pop
 assert(Wire.regs[2] & (1u<<PIN_MAIN_POWER));
 assert((Wire.regs[2] & (1u<<PIN_SCREEN_SD_POWER)) && (Wire.regs[2] & (1u<<PIN_TOUCH_RESET)));
 assert((Wire.regs[6] & ((1u<<PIN_MAIN_POWER)|(1u<<PIN_SCREEN_SD_POWER)|(1u<<PIN_TOUCH_RESET)))==0);
 // Booted once means settled: repeated calls write nothing more.
 const auto settled=Wire.transactions.size();
 assert(ensureBooted() && Wire.transactions.size()==settled);
 // Buttons come from expander port 0, active low, sampled at most every 20 ms.
 Wire.input={0x7f,0xff}; assert(readButtons()==0xff7f);   // P0.7 is Down
 clockMs+=21; Wire.input={0xff,0xff}; assert(readButtons()==0xffff);
 clockMs+=21; Wire.input={0xff,0xfe}; assert(readButtons()==0xfeff);  // P1.0 is Up
 clockMs+=21; assert(readButtons()==0xfeff);              // held state survives reads
 clockMs+=21; Wire.fail=true; assert(readButtons()==0xfeff); // one failed read keeps the sample
 clockMs+=2001; assert(readButtons()==0xffff);            // past the hold window: released
 Wire.fail=false;
 // Amplifier routing: select is tied low, enable follows the request.
 assert(setAmplifier(true) && (Wire.regs[2] & (1u<<PIN_AMP_ENABLE)));
 assert(setAmplifier(false) && !(Wire.regs[2] & (1u<<PIN_AMP_ENABLE)));
 assert(!(Wire.regs[2] & (1u<<PIN_AMP_SELECT)));
 // A bounded power-off: amp off, both rails on, the key toggled every 100 ms and
 // left asserted so the power switch cuts power.
 Wire.transactions.clear(); waits.clear();
 assert(powerOff(600));
 assert(waits.size()==6);                                  // three on/off pulse pairs
 int pulses=0, last=0;
 for (auto& tx : Wire.transactions) {
   if (tx.data.size()!=3) continue;                        // skip register-pointer reads
   assert(tx.address==0x20 && tx.data[0]==2);              // never write the charger
   const uint16_t value=uint16_t(tx.data[1] | (tx.data[2]<<8));
   assert((value & (1u<<PIN_MAIN_POWER)) && (value & (1u<<PIN_SCREEN_SD_POWER)));
   assert(!(value & (1u<<PIN_AMP_ENABLE)));
   const int pulse=(value>>PIN_POWER_PULSE)&1;
   if (pulse!=last) { ++pulses; last=pulse; }
 }
 assert(pulses>=6 && last==1);
 // The blocking legacy pulse drives the motor pin high for exactly its duration.
 waits.clear(); motorWentHigh=false;
 vibrate(35);
 assert(waits==std::vector<unsigned>{35} && motorWentHigh);
 Wire.fail=false; Wire.input={0xff,0xff};
 InputManager input;
 input.begin();
 auto sample=[&]() { clockMs+=25; input.update(); clockMs+=25; input.update(); };
 sample();
 gpio0=LOW; sample();
 assert(input.isPressed(InputManager::BTN_CONFIRM));
 assert(!input.isPressed(InputManager::BTN_BACK));
 gpio0=HIGH; sample(); assert(!input.isPressed(InputManager::BTN_CONFIRM));
 auto touch=[&](unsigned x,unsigned y,unsigned count) {
   Wire.touch={static_cast<uint8_t>(count),static_cast<uint8_t>(x>>8),static_cast<uint8_t>(x),
               static_cast<uint8_t>(y>>8),static_cast<uint8_t>(y)};
   assert(touchIrq); touchIrq(touchArg); sample();
 };
 // The bezel page zones report the previous/next navigation keys (BTN_UP/BTN_DOWN),
 // not the side buttons; the screen contact must not add any other direction.
 for (auto [x,key] : {std::pair{400u,InputManager::BTN_UP},std::pair{240u,InputManager::BTN_DOWN}}) {
   touch(x,900,1); assert(input.isPressed(key));
   const auto other = key==InputManager::BTN_UP ? InputManager::BTN_DOWN : InputManager::BTN_UP;
   assert(!input.isPressed(other) && !input.isPressed(InputManager::BTN_LEFT) &&
          !input.isPressed(InputManager::BTN_RIGHT));
   touch(x,900,0); assert(!input.isPressed(key));
 }
 touch(400,900,1); Wire.fail=true; sample();
 assert(!input.isPressed(InputManager::BTN_UP));
 Wire.fail=false; clockMs+=2001; touch(0,0,0);
 // Existing Home tap/hold events remain independent of navigation button bits.
 touch(80,900,1);
 Wire.touch[0]=0; touchIrq(touchArg); clockMs+=25; input.update();
 assert(input.wasHomeKeyTapped() && !input.wasHomeKeyLongPressed());
 sample(); assert(!input.wasHomeKeyTapped());
 touch(80,900,1); clockMs+=700; input.update();
 assert(input.wasHomeKeyLongPressed());
 Wire.touch[0]=0; touchIrq(touchArg); clockMs+=25; input.update();
 assert(!input.wasHomeKeyTapped() && !input.wasHomeKeyLongPressed());

 // One-frame feedback edges use real InputManager.cpp, before debounce/semantic actions.
 auto edge=[&](unsigned x,unsigned y,unsigned count) {
   Wire.touch={static_cast<uint8_t>(count),static_cast<uint8_t>(x>>8),static_cast<uint8_t>(x),
               static_cast<uint8_t>(y>>8),static_cast<uint8_t>(y)};
   touchIrq(touchArg); clockMs+=25; input.update();
 };
 for (auto [x,y] : {std::pair{80u,900u},std::pair{400u,900u},std::pair{240u,900u},
                    std::pair{0u,0u},std::pair{479u,799u}}) {
   edge(x,y,1); assert(input.wasTouchContactPressed());
   edge(x,y,1); assert(!input.wasTouchContactPressed());
   clockMs+=700; input.update(); assert(!input.wasTouchContactPressed());
   edge(x,y,0); assert(!input.wasTouchContactPressed());
 }
 edge(0,0,1); assert(input.wasTouchContactPressed());
 edge(100,200,1); assert(!input.wasTouchContactPressed()); // swipe starts only once
 edge(200,300,1); assert(!input.wasTouchContactPressed());
 edge(240,900,1); assert(!input.wasTouchContactPressed()); // screen -> bezel cancels
 edge(0,0,0);
 edge(400,900,1); assert(input.wasTouchContactPressed());
 input.suppressTouchContact(); assert(!input.wasTouchContactPressed());
 edge(400,900,1); assert(!input.wasTouchContactPressed());
 edge(240,900,1); assert(!input.wasTouchContactPressed()); // held across owners
 edge(0,0,0);
 edge(80,900,1); assert(input.wasTouchContactPressed());
 Wire.fail=true; edge(80,900,1); assert(!input.wasTouchContactPressed());
 Wire.fail=false; clockMs+=2001;
 edge(80,900,1); assert(!input.wasTouchContactPressed()); // must return idle first
 edge(0,0,0); edge(80,900,1); assert(input.wasTouchContactPressed());
 edge(0,0,0);
 // Screen contacts obey the same suppression, owner transition and fault barriers.
 edge(100,200,1); assert(input.wasTouchContactPressed());
 input.clearTouchTapEvent(); assert(!input.wasTouchContactPressed());
 edge(100,200,1); assert(!input.wasTouchContactPressed());
 edge(100,200,0); assert(!input.wasTouchContactPressed());
 edge(100,200,1); assert(input.wasTouchContactPressed());
 input.suppressTouchContact(); assert(!input.wasTouchContactPressed());
 edge(100,200,1); assert(!input.wasTouchContactPressed());
 edge(100,200,0); assert(!input.wasTouchContactPressed());
 edge(100,200,1); assert(input.wasTouchContactPressed());
 Wire.fail=true; edge(100,200,1); assert(!input.wasTouchContactPressed());
 Wire.fail=false; clockMs+=2001;
 edge(100,200,1); assert(!input.wasTouchContactPressed());
 edge(100,200,0); edge(100,200,1); assert(input.wasTouchContactPressed());
 edge(80,900,1); assert(!input.wasTouchContactPressed());
 edge(100,200,1); assert(!input.wasTouchContactPressed()); // cannot re-enter screen until release
 edge(0,0,0);
 gpio0=LOW; sample(); assert(!input.wasTouchContactPressed());
 gpio0=HIGH; sample();
 Wire.transactions.clear();
 input.prepareForDeepSleep(); assert(!input.wasTouchContactPressed());
 assert(Wire.transactions.size()==1);
 assert(Wire.transactions[0].address==0x15);
 assert((Wire.transactions[0].data==std::vector<uint8_t>{0xA5,0x03}));
 // Failed sleep command still completes shutdown; a new boot resets touch.
 InputManager failedSleep; failedSleep.begin(); Wire.fail=true;
 failedSleep.prepareForDeepSleep(); Wire.fail=false;

#if FREEINK_CAP_HAPTIC
 // This board declares the motor and exposes the level setting. The pulse timing,
 // timer ownership and sleep parking moved into the SDK's HapticManager, which has
 // its own host trace (freeink-sdk/libs/hardware/HapticManager/test/host).
 static_assert(HasHapticSetting<CrossPointSettings>::value);
 assert(CrossPointSettings::getInstance().hapticFeedbackLevel==CrossPointSettings::HAPTIC_FEEDBACK_MEDIUM);
#else
 static_assert(FREEINK_CAP_HAPTIC==0);
 static_assert(!HasHapticSetting<CrossPointSettings>::value);
#endif
}
'''.replace("TRANSFORM", transform)
            (tmp / "test.cpp").write_text(source)
            for flags in ([], ["-DFREEINK_CAP_HAPTIC=0"]):
                subprocess.run(["c++", "-std=c++20", "-pthread", "-Wall", "-Wextra", "-Werror",
                                "-I" + str(tmp), "-I" + str(SDK / "BoardConfig/include"),
                                "-I" + str(SDK / "InputManager/include"), "-DFREEINK_DEVICE_METALIO_EINK4=1",
                                "-I" + str(ROOT / "src"), "-I" + str(ROOT / "lib/Epub"),
                                *flags, str(SDK / "InputManager/src/InputManager.cpp"), str(tmp / "test.cpp"),
                                "-o", str(tmp / "test")], check=True)
                subprocess.run([str(tmp / "test")], check=True)


    def test_firmware_scanner_checks_metalio_across_chunk_boundaries(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = pathlib.Path(directory)
            (tmp / "BoardConfig.h").write_text("#define FREEINK_DEVICE_METALIO_EINK4 1\n")
            (tmp / "test.cpp").write_text(r'''
#include <FirmwareBoardTag.h>
#include <cassert>
#include <cstring>
int main() {
  assert(board_tag::boardNameLen()==std::strlen("metalio_eink4"));
  const char* tags[]={"CROSSPOINT-BOARD-V1:metalio_eink4;",
                      "CROSSPOINT-BOARD-V1:waveshare_epaper_397;",
                      "CROSSPOINT-BOARD-V1:x4;"};
  for (unsigned i=0;i<3;++i) for (size_t split=0;split<=std::strlen(tags[i]);++split) {
    board_tag::Scanner scanner;
    auto data=reinterpret_cast<const uint8_t*>(tags[i]);
    scanner.feed(data,split);
    scanner.feed(data+split,std::strlen(tags[i])-split);
    assert(scanner.mismatch()==(i!=0));
  }
}
''')
            subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I" + str(tmp), "-I" + str(ROOT / "src/network"),
                            str(ROOT / "src/network/FirmwareBoardTag.cpp"), str(tmp / "test.cpp"),
                            "-o", str(tmp / "test")], check=True)
            subprocess.run([str(tmp / "test")], check=True)


if __name__ == "__main__":
    unittest.main()
