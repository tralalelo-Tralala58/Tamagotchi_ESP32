#include <Arduino.h>
#include <SPI.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <stddef.h>

// Parameters recovered from the original ESP32-C3 flash image.
constexpr int TFT_SCK = 4, TFT_MOSI = 5, TFT_DC = 6, TFT_RST = 7, TFT_CS = -1;
constexpr int LED_PIN = 3, BUZZER_PIN = 10;
enum Button { Up, Down, Left, Right, ButtonCount };
constexpr uint8_t buttonPins[ButtonCount] = {0, 20, 1, 21};
constexpr int Width = 240, Height = 240;
constexpr uint16_t BG = 0xEF3C, Ink = 0x39C7, Pink = 0xF5D6, Green = 0x35A9;
constexpr uint16_t Snow = 0xFFFF, Night = 0x10A5, Gold = 0xFE60;
// Forest's warm ruddy coat, darker ticking and pale chin from the reference.
constexpr uint16_t Ginger = 0xBAA8, Stripe = 0x7964, Cream = 0xEDB3, HatRed = 0xD147;
constexpr uint16_t FurFace = 0xD3CA, FurLight = 0xE4D0, FurDark = 0x92A6;
constexpr uint16_t Ice = 0xCEFB, SnowShadow = 0xA69C, Evergreen = 0x246B;
constexpr uint16_t Sky = 0x21CB, SkyLight = 0x6C98;
#ifndef TFT_SPI_HZ
#define TFT_SPI_HZ 20000000
#endif
Adafruit_ST7789 tft(&SPI, TFT_CS, TFT_DC, TFT_RST);
// One RGB565 framebuffer (112.5 KiB). All rendering happens here before transfer.
GFXcanvas16 frame(Width, Height);
void presentRect(int x, int y, int w, int h) {
    uint16_t *pixels = frame.getBuffer();
    if (!pixels) return;
    if (x == 0 && w == Width) {
        tft.drawRGBBitmap(x, y, pixels + y * Width, w, h);
        return;
    }
    tft.startWrite();
    tft.setAddrWindow(x, y, w, h);
    for (int row = 0; row < h; ++row)
        tft.writePixels(pixels + (y + row) * Width + x, w, true, false);
    tft.endWrite();
}
void presentFrame() { presentRect(0, 0, Width, Height); }
U8G2_FOR_ADAFRUIT_GFX text;
Preferences prefs;

// Byte-compatible with bunny_v3/state: FNV-1a checksum over the first 28 bytes.
struct PetState {
    uint32_t magic = 0x42554E33;
    int16_t joy = 80, full = 75, energy = 85;
    uint8_t sleeping = 0, padding = 0;
    uint32_t minuteRemainder = 0, minutes = 0, ageSeconds = 0;
    uint16_t record = 0, reserved = 0;
    uint32_t checksum = 0;
};
static_assert(sizeof(PetState) == 32 && offsetof(PetState, checksum) == 28);
PetState pet;
uint32_t hashState(const PetState &state) {
    uint32_t hash = 2166136261u;
    const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&state);
    for (size_t i = 0; i < offsetof(PetState, checksum); ++i) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}
bool prefsReady = false;
uint32_t lastSave = 0, startedTick = 0, flashUntil = 0;
void savePet() {
    if (!prefsReady) return;
    pet.checksum = hashState(pet);
    if (prefs.putBytes("state", &pet, sizeof(pet)) == sizeof(pet)) lastSave = millis();
}
void loadPet() {
    prefsReady = prefs.begin("bunny_v3", false);
    PetState old;
    if (prefsReady && prefs.getBytesLength("state") == sizeof(old) &&
        prefs.getBytes("state", &old, sizeof(old)) == sizeof(old) &&
        old.magic == pet.magic && old.checksum == hashState(old)) {
        pet = old;
        pet.joy = constrain(pet.joy, 0, 100);
        pet.full = constrain(pet.full, 0, 100);
        pet.energy = constrain(pet.energy, 0, 100);
        pet.minuteRemainder %= 60;
    }
}

enum class Screen { Home, Menu, Kitchen, Bedroom, Race, NewYear };
Screen screen = Screen::Home;
const char *menuLabels[] = {"КУХНЯ", "СПАЛЬНЯ", "САНКИ", "НОВЫЙ ГОД", "ФОРЕСТ"};
int selected = 0;
struct ButtonState { bool raw = false, stable = false; uint32_t changed = 0; };
ButtonState buttons[ButtonCount];

// Jingle Bells, J. Pierpont, chorus from College Songs (H. R. Waite, 1887), p. 70.
// Public-domain score: https://en.wikisource.org/wiki/Page:College_Songs_(Waite,_1887).djvu/76
// Transposed to C major and adapted to a monophonic piezo buzzer.
struct Note { uint16_t hz, ms; };
constexpr uint16_t C5=523, D5=587, E5=659, F5=698, G5=784;
constexpr uint16_t Q=240;
constexpr Note festive[] = {
    {E5,Q},{E5,Q},{E5,2*Q},{E5,Q},{E5,Q},{E5,2*Q},
    {E5,Q},{G5,Q},{C5,Q+Q/2},{D5,Q/2},{E5,4*Q},
    {F5,Q},{F5,Q},{F5,Q+Q/2},{F5,Q/2},{F5,Q},{E5,Q},{E5,Q},{E5,Q/2},{E5,Q/2},
    {E5,Q},{D5,Q},{D5,Q},{E5,Q},{D5,2*Q},{G5,2*Q},
    {E5,Q},{E5,Q},{E5,2*Q},{E5,Q},{E5,Q},{E5,2*Q},
    {E5,Q},{G5,Q},{C5,Q+Q/2},{D5,Q/2},{E5,4*Q},
    {F5,Q},{F5,Q},{F5,Q+Q/2},{F5,Q/2},{F5,Q},{E5,Q},{E5,Q},{E5,Q/2},{E5,Q/2},
    {G5,Q},{G5,Q},{F5,Q},{D5,Q},{C5,4*Q}
};
bool ledReady = false, buzzerReady = false, playing = false;
size_t noteIndex = 0;
uint32_t noteAt = 0, noteOffAt = 0, beepUntil = 0;
bool noteSounding = false;
void silence() { if (buzzerReady) ledcWriteTone(BUZZER_PIN, 0); }
void stopMusic() { playing = false; noteSounding = false; silence(); }
void beep(uint16_t frequency, uint16_t duration = 55) {
    stopMusic();
    if (buzzerReady) ledcWriteTone(BUZZER_PIN, frequency);
    beepUntil = millis() + duration;
}
void startMusic() { silence(); playing = true; noteSounding = false; noteIndex = 0; noteAt = millis(); beepUntil = 0; }
void soundUpdate(uint32_t now) {
    if (playing && int32_t(now - noteAt) >= 0) {
        if (noteIndex >= sizeof(festive) / sizeof(festive[0])) { stopMusic(); return; }
        const Note &note = festive[noteIndex++];
        if (buzzerReady) ledcWriteTone(BUZZER_PIN, note.hz);
        noteSounding = true;
        noteAt = now + note.ms;
        noteOffAt = noteAt - min<uint16_t>(30, note.ms / 5);
    } else if (playing && noteSounding && int32_t(now - noteOffAt) >= 0) {
        silence(); noteSounding = false;
    } else if (!playing && beepUntil && int32_t(now - beepUntil) >= 0) {
        silence(); beepUntil = 0;
    }
}

void label(int x, int y, const char *value, uint16_t colour = Ink) {
    text.setForegroundColor(colour);
    text.setFontMode(1);
    text.setCursor(x, y);
    text.print(value);
}
void centered(int y, const char *value, uint16_t colour = Ink) {
    label((Width - text.getUTF8Width(value)) / 2, y, value, colour);
}
void header(const char *title, uint16_t background = BG, uint16_t colour = Ink) {
    frame.fillScreen(background);
    text.setFont(u8g2_font_10x20_t_cyrillic);
    centered(24, title, colour);
}
void footer(const char *value, uint16_t background = BG, uint16_t colour = Ink) {
    frame.fillRect(0, 220, Width, 20, background);
    text.setFont(u8g2_font_6x12_t_cyrillic);
    centered(234, value, colour);
    text.setFont(u8g2_font_10x20_t_cyrillic);
}
void snowflake(int x, int y, int r, uint16_t colour=Snow) {
    frame.drawFastVLine(x,y-r,2*r+1,colour);
    frame.drawLine(x-r,y-r/2,x+r,y+r/2,colour);
    frame.drawLine(x-r,y+r/2,x+r,y-r/2,colour);
    if (r >= 4) {
        frame.drawLine(x,y-r+2,x-2,y-r+4,colour);
        frame.drawLine(x,y-r+2,x+2,y-r+4,colour);
        frame.drawLine(x,y+r-2,x-2,y+r-4,colour);
        frame.drawLine(x,y+r-2,x+2,y+r-4,colour);
    }
}
void pine(int x, int bottom, int h, bool decorated=false) {
    int w=h/3;
    frame.fillRect(x-2,bottom-h/6,5,h/6,0x9367);
    frame.fillTriangle(x,bottom-h,x-w/2,bottom-h/2,x+w/2,bottom-h/2,Evergreen);
    frame.fillTriangle(x,bottom-h*3/4,x-w*3/4,bottom-h/4,x+w*3/4,bottom-h/4,0x2D6D);
    frame.fillTriangle(x,bottom-h/2,x-w,bottom-5,x+w,bottom-5,0x1D0A);
    frame.drawLine(x,bottom-h,x-w/2,bottom-h/2,Snow);
    frame.drawLine(x-w/2,bottom-h/2,x-1,bottom-h/2,Snow);
    frame.drawLine(x-w,bottom-5,x-3,bottom-5,Ice);
    if(decorated) {
        frame.fillCircle(x,bottom-h*3/4,2,Gold);
        frame.fillCircle(x-w/2,bottom-h/3,2,ST77XX_RED);
        frame.fillCircle(x+w/2,bottom-h/5,2,Gold);
    }
}
void cabin(int x, int y, int w, int h) {
    frame.fillRect(x,y,w,h,0xA548);
    frame.fillRect(x+w-9,y-12,7,17,0x9845);
    frame.fillTriangle(x-5,y+2,x+w/2,y-h/2,x+w+5,y+2,0x6425);
    frame.drawLine(x-5,y+1,x+w/2,y-h/2,Snow);
    frame.drawLine(x+w/2,y-h/2,x+w+5,y+1,Snow);
    frame.fillRoundRect(x+w/2-5,y+h/2,10,h/2,2,0x5944);
    frame.fillRect(x+5,y+6,10,9,Gold);
    frame.fillRect(x+w-15,y+6,10,9,Gold);
    frame.drawFastVLine(x+9,y+6,9,0xA548);
    frame.drawFastVLine(x+w-10,y+6,9,0xA548);
}
void winterLandscape(bool staticSnow=true) {
    frame.fillScreen(Sky);
    frame.fillRect(0,57,Width,62,0x3B52);
    frame.fillRect(0,119,Width,36,SkyLight);
    frame.fillCircle(202,30,17,0xFFF2);
    frame.fillTriangle(0,145,54,49,116,145,0x5C96);
    frame.fillTriangle(38,145,141,54,216,145,0x4C36);
    frame.fillTriangle(132,145,205,61,239,145,0x6CB7);
    frame.fillTriangle(36,81,54,49,74,81,Ice);
    frame.fillTriangle(117,82,141,54,163,82,Ice);
    frame.fillTriangle(188,82,205,61,213,82,Ice);
    frame.fillTriangle(195,83,205,61,208,88,Ice);
    frame.fillEllipse(57,174,95,37,Ice);
    frame.fillEllipse(182,185,108,44,Snow);
    frame.fillRect(0,185,Width,55,Snow);
    cabin(7,143,41,26); cabin(188,152,42,27);
    pine(19,211,57,true); pine(219,219,66,true);
    pine(47,218,36); pine(191,224,40);
    if(staticSnow) for(int i=0;i<24;++i) {
        int x=4+(i*47)%232, y=8+(i*31)%171;
        if(i%3==0) snowflake(x,y,3,Ice); else frame.fillCircle(x,y,1,Snow);
    }
}
// A simple hand-drawn style: solid ginger coat, large ears and olive eyes.
void catEyes(int x,int y,bool closed) {
    for(int side : {-1,1}) {
        int ex=x+side*20, ey=y-4;
        frame.fillEllipse(ex,ey,13,13,Ginger);
        if(closed) {
            frame.drawLine(ex-8,ey,ex,ey+4,Ink);
            frame.drawLine(ex,ey+4,ex+8,ey,Ink);
        } else {
            frame.fillCircle(ex,ey,11,0x83C6);
            frame.fillCircle(ex,ey,8,Ink);
            frame.fillCircle(ex-3,ey-4,2,Snow);
        }
    }
}
void catMouth(int x,int y,bool open) {
    if(open) frame.fillEllipse(x,y+21,10,7,Ink);
    else {
        frame.drawLine(x,y+16,x-6,y+21,Ink);
        frame.drawLine(x,y+16,x+6,y+21,Ink);
    }
}
void cat(int x,int y,bool asleep,bool blink=false,bool mouthOpen=false) {
    frame.fillEllipse(x+35,y+46,24,10,Ginger);
    frame.fillEllipse(x,y+38,34,35,Ginger);
    frame.fillEllipse(x,y+47,17,21,Cream);
    frame.fillEllipse(x-21,y+65,17,8,Ginger);
    frame.fillEllipse(x+21,y+65,17,8,Ginger);
    // Broad bases are hidden under the head so the ears join it cleanly.
    frame.fillTriangle(x-44,y-63,x-47,y-6,x-8,y-21,Ginger);
    frame.fillTriangle(x+44,y-63,x+47,y-6,x+8,y-21,Ginger);
    frame.fillTriangle(x-40,y-54,x-40,y-20,x-20,y-25,Pink);
    frame.fillTriangle(x+40,y-54,x+40,y-20,x+20,y-25,Pink);
    frame.fillEllipse(x,y,44,35,Ginger);
    frame.fillEllipse(x,y+23,23,11,Cream);
    catEyes(x,y,asleep||blink);
    frame.fillTriangle(x-6,y+11,x+6,y+11,x,y+17,FurDark);
    catMouth(x,y,mouthOpen);
    for(int side : {-1,1}) {
        frame.drawLine(x+side*18,y+18,x+side*45,y+15,Cream);
        frame.drawLine(x+side*18,y+22,x+side*45,y+25,Cream);
    }
    // Small red hat, white trim and pompom between the ears.
    frame.fillTriangle(x-22,y-31,x-6,y-68,x+25,y-31,HatRed);
    frame.fillRoundRect(x-25,y-37,51,10,5,Snow);
    frame.fillCircle(x-6,y-68,7,Snow);
}
bool blinkClosed = false;
int petDrawX=120, petDrawY=101;
bool feeding=false;
uint32_t feedAt=0, feedFrameAt=0;
constexpr uint32_t FeedFlight=580, FeedDuration=880;
void drawForest(int x,int y,bool asleep) {
    petDrawX=x; petDrawY=y; blinkClosed=false; cat(x,y,asleep);
}
void restoreSnowBackground();
void paintSnow();
void updateBlink(uint32_t now) {
    bool active = screen == Screen::Home || screen == Screen::Kitchen;
    bool shouldClose = (now % 3600) > 3430;
    if (!active || pet.sleeping || feeding || blinkClosed == shouldClose) return;
    blinkClosed = shouldClose;
    if(screen==Screen::Home) restoreSnowBackground();
    catEyes(petDrawX,petDrawY,blinkClosed);
    if(screen==Screen::Home) paintSnow();
    presentRect(petDrawX-34,petDrawY-18,68,29);
}
void meter(int y, const char *name, int value, uint16_t colour) {
    text.setFont(u8g2_font_6x12_t_cyrillic);
    label(10, y + 9, name);
    frame.drawRoundRect(86, y, 116, 10, 3, Ink);
    frame.fillRect(88, y + 2, 112 * value / 100, 6, colour);
    char number[5]; snprintf(number, sizeof(number), "%d", value); label(208, y + 9, number);
}
// A shared animated layer for Home, Menu and New Year. Small saved patches
// restore the scene before rendering the next set of flakes.
constexpr int FlakeCount=34, SideFlakeCount=24, FlakePatch=9, FlakeRadius=4;
struct SnowParticle {
    float x,y,speed,sway;
    int oldX,oldY,radius;
    uint16_t background[FlakePatch*FlakePatch];
};
struct SnowMask { int left,top,right,bottom; };
SnowParticle snowParticles[FlakeCount];
SnowMask snowMasks[10];
int snowMaskCount=0;
bool snowReady=false;
Screen snowScene=Screen::Home;
uint32_t snowAt=0;
void clearSnowMasks() { snowMaskCount=0; }
void addSnowMask(int left,int top,int right,int bottom) {
    if(snowMaskCount>=10) return;
    snowMasks[snowMaskCount++]={max(0,left),max(0,top),min(Width-1,right),min(Height-1,bottom)};
}
void protectSnowLabel(int baseline,const char *value,int height) {
    int w=text.getUTF8Width(value), x=(Width-w)/2;
    addSnowMask(x-3,baseline-height,x+w+3,baseline+3);
}
void protectSnowFooter(const char *value) {
    text.setFont(u8g2_font_6x12_t_cyrillic);
    protectSnowLabel(234,value,12);
    text.setFont(u8g2_font_10x20_t_cyrillic);
}
bool insideTriangle(int x,int y,int ax,int ay,int bx,int by,int cx,int cy) {
    int a=(bx-ax)*(y-ay)-(by-ay)*(x-ax);
    int b=(cx-bx)*(y-by)-(cy-by)*(x-bx);
    int c=(ax-cx)*(y-cy)-(ay-cy)*(x-cx);
    return (a>=0 && b>=0 && c>=0) || (a<=0 && b<=0 && c<=0);
}
bool pineOccludes(int x,int y,int center,int bottom,int h) {
    int w=h/3;
    if(x<center-w || x>center+w || y<bottom-h || y>bottom) return false;
    return insideTriangle(x,y,center,bottom-h,center-w/2,bottom-h/2,center+w/2,bottom-h/2) ||
           insideTriangle(x,y,center,bottom-h*3/4,center-w*3/4,bottom-h/4,center+w*3/4,bottom-h/4) ||
           insideTriangle(x,y,center,bottom-h/2,center-w,bottom-5,center+w,bottom-5) ||
           (x>=center-2 && x<=center+2 && y>=bottom-h/6);
}
bool cabinOccludes(int x,int y,int left,int top,int w,int h) {
    if(x<left-5 || x>left+w+5 || y<top-h/2 || y>top+h) return false;
    return (x>=left && x<left+w && y>=top && y<top+h) ||
           (x>=left+w-9 && x<left+w-2 && y>=top-12 && y<top+5) ||
           insideTriangle(x,y,left-5,top+2,left+w/2,top-h/2,left+w+5,top+2);
}
bool winterForegroundOccludes(int x,int y) {
    // These shapes match the houses and trees drawn by winterLandscape().
    if(y<125) return false;
    return cabinOccludes(x,y,7,143,41,26) || cabinOccludes(x,y,188,152,42,27) ||
           pineOccludes(x,y,19,211,57) || pineOccludes(x,y,219,219,66) ||
           pineOccludes(x,y,47,218,36) || pineOccludes(x,y,191,224,40);
}
int activeFlakeCount() { return snowScene==Screen::NewYear ? FlakeCount : SideFlakeCount; }
int sideSnowLeft(int index) {
    if(snowScene==Screen::NewYear) return 5;
    if(index%2==0) return 5;
    return snowScene==Screen::Home ? 185 : 201;
}
int sideSnowRight(int index) {
    if(snowScene==Screen::NewYear) return Width-5;
    if(index%2) return Width-5;
    return snowScene==Screen::Home ? 55 : 39;
}
bool snowPixelProtected(int x,int y) {
    for(int i=0;i<snowMaskCount;++i) {
        const auto &mask=snowMasks[i];
        if(x>=mask.left && x<=mask.right && y>=mask.top && y<=mask.bottom) return true;
    }
    return (screen==Screen::Home || screen==Screen::Menu) && winterForegroundOccludes(x,y);
}
void drawSnowPixel(int x,int y) {
    if(x<0 || x>=Width || y<0 || y>=Height || snowPixelProtected(x,y)) return;
    // White snow on dark surfaces, blue-grey on pale surfaces so flakes stay visible.
    uint16_t bg=frame.getBuffer()[y*Width+x];
    int light=((bg>>11)&31)*2+((bg>>5)&63)+((bg&31)*2);
    frame.drawPixel(x,y,light>132 ? 0x7CFC : Snow);
}
void drawAnimatedFlake(const SnowParticle &flake) {
    int x=flake.oldX,y=flake.oldY,r=flake.radius;
    for(int d=-r;d<=r;++d) {
        drawSnowPixel(x,y+d);
        drawSnowPixel(x+d,y+d/2);
        drawSnowPixel(x+d,y-d/2);
    }
}
void initSnow() {
    snowScene=screen;
    for(int i=0;i<activeFlakeCount();++i) {
        auto &flake=snowParticles[i];
        // New Year retains the original full-screen distribution. Other scenes use side bands.
        if(screen==Screen::NewYear) flake.x=5+((i*71+random(15))%230);
        else {
            int left=sideSnowLeft(i), right=sideSnowRight(i);
            flake.x=left+((i*17+random(9))%(right-left+1));
        }
        flake.y=5+((i*37+random(17))%230);
        flake.radius=1+random(4);
        flake.speed=19+flake.radius*8+random(18);
        flake.sway=(i%2 ? 1 : -1)*(3+random(10));
    }
    snowReady=true;
    snowScene=screen;
}
void restoreSnowBackground() {
    uint16_t *pixels=frame.getBuffer();
    for(int i=0;i<activeFlakeCount();++i) {
        auto &flake=snowParticles[i];
        for(int row=0;row<FlakePatch;++row)
            memcpy(pixels+(flake.oldY-FlakeRadius+row)*Width+flake.oldX-FlakeRadius,
                   flake.background+row*FlakePatch,FlakePatch*sizeof(uint16_t));
    }
}
void paintSnow() {
    uint16_t *pixels=frame.getBuffer();
    // Capture all backgrounds before drawing any flake, including overlapping ones.
    for(int i=0;i<activeFlakeCount();++i) {
        auto &flake=snowParticles[i];
        flake.oldX=int(flake.x); flake.oldY=int(flake.y);
        for(int row=0;row<FlakePatch;++row)
            memcpy(flake.background+row*FlakePatch,
                   pixels+(flake.oldY-FlakeRadius+row)*Width+flake.oldX-FlakeRadius,
                   FlakePatch*sizeof(uint16_t));
    }
    for(int i=0;i<activeFlakeCount();++i) drawAnimatedFlake(snowParticles[i]);
}
void startSnowScene() {
    if(!snowReady || snowScene!=screen) initSnow();
    paintSnow();
    snowAt=millis();
}
// Compose a tiny contiguous block for each changed rectangle before sending it.
// This also avoids a separate SPI write for every row of a snowflake patch.
void presentSnowRect(int x,int y,int w,int h) {
    constexpr int SnowTransferSide=24;
    if(w>SnowTransferSide || h>SnowTransferSide) { presentRect(x,y,w,h); return; }
    uint16_t patch[SnowTransferSide*SnowTransferSide];
    const uint16_t *pixels=frame.getBuffer();
    for(int row=0;row<h;++row)
        memcpy(patch+row*w,pixels+(y+row)*Width+x,w*sizeof(uint16_t));
    tft.drawRGBBitmap(x,y,patch,w,h);
}
void updateSnow(uint32_t now) {
    if(!snowReady || snowScene!=screen ||
       (screen!=Screen::Home && screen!=Screen::Menu && screen!=Screen::NewYear) || now-snowAt<40) return;
    const float elapsed=min(now-snowAt,150UL)/1000.0f;
    snowAt=now;
    int oldX[FlakeCount],oldY[FlakeCount];
    restoreSnowBackground();
    for(int i=0;i<activeFlakeCount();++i) {
        auto &flake=snowParticles[i];
        oldX[i]=flake.oldX; oldY[i]=flake.oldY;
        flake.y+=flake.speed*elapsed;
        flake.x+=flake.sway*elapsed;
        int left=sideSnowLeft(i),right=sideSnowRight(i);
        if(flake.x<left || flake.x>right) {
            flake.x=constrain(flake.x,float(left),float(right));
            flake.sway=-flake.sway;
        }
        if(flake.y>Height-5) { flake.y=5; flake.x=left+random(right-left+1); }
    }
    paintSnow();
    for(int i=0;i<activeFlakeCount();++i) {
        const auto &flake=snowParticles[i];
        int dx=abs(flake.oldX-oldX[i]),dy=abs(flake.oldY-oldY[i]);
        if(!dx && !dy) continue;
        if(dx>12 || dy>12) {
            presentSnowRect(oldX[i]-FlakeRadius,oldY[i]-FlakeRadius,FlakePatch,FlakePatch);
            presentSnowRect(flake.oldX-FlakeRadius,flake.oldY-FlakeRadius,FlakePatch,FlakePatch);
        } else {
            int x=min(oldX[i],flake.oldX)-FlakeRadius,y=min(oldY[i],flake.oldY)-FlakeRadius;
            presentSnowRect(x,y,dx+FlakePatch,dy+FlakePatch);
        }
    }
}
void drawHome() {
    winterLandscape(false);
    clearSnowMasks();
    text.setFont(u8g2_font_10x20_t_cyrillic);
    centered(23,"ФОРЕСТ",Snow);
    protectSnowLabel(23,"ФОРЕСТ",20);
    frame.fillEllipse(120,169,66,8,SnowShadow);
    drawForest(120,98,pet.sleeping);
    frame.fillRoundRect(3,174,234,44,9,0xEF7D);
    meter(177,"СЫТОСТЬ",pet.full,Green);
    meter(191,"РАДОСТЬ",pet.joy,Pink);
    meter(205,"ЭНЕРГИЯ",pet.energy,0x5DFF);
    addSnowMask(3,174,237,218); // HUD is in front of the snow.
    addSnowMask(58,27,182,174); // Forest, including ears, body and tail.
    addSnowMask(0,220,239,239);
    footer("ЛЮБАЯ КНОПКА: МЕНЮ",Night,Snow);
    protectSnowFooter("ЛЮБАЯ КНОПКА: МЕНЮ");
    startSnowScene();
    presentFrame();
}
void drawMenu() {
    winterLandscape(false);
    clearSnowMasks();
    frame.fillRoundRect(38,7,164,29,12,Night);
    text.setFont(u8g2_font_10x20_t_cyrillic);
    centered(27,"МИР ФОРЕСТА",Snow);
    addSnowMask(38,7,202,36); // Title panel in front of the snowfall.
    for(int i=0;i<5;++i) {
        const int y=43+i*34;
        const bool active=i==selected;
        frame.fillRoundRect(48,y+2,145,30,9,0x1930);
        frame.fillRoundRect(44,y,152,29,9,active ? Gold : 0xEF7D);
        if(active) {
            frame.drawRoundRect(44,y,152,29,9,Snow);
            snowflake(53,y+14,4,Ink);
            snowflake(187,y+14,4,Ink);
        }
        centered(y+21,menuLabels[i],active ? Night : Ink);
        addSnowMask(44,y,196,y+31);
    }
    footer("UP/DOWN: MOVE  RIGHT: OK",Night,Snow);
    addSnowMask(0,220,239,239);
    startSnowScene();
    presentFrame();
}
constexpr int FishX=163,FishY=181;
void drawFish(int x,int y,int size) {
    int w=size/2,h=max(2,size/4);
    frame.fillEllipse(x,y,w,h,0x7DDF);
    frame.fillTriangle(x+w-3,y,x+w+h,y-h,x+w+h,y+h,0x4C7F);
    frame.fillTriangle(x,y-h,x+4,y-h-4,x+7,y-h,0x4C7F);
    frame.fillCircle(x-w/2,y-2,max(1,size/15),Ink);
}
void drawKitchenScene(uint32_t now) {
    // Wallpaper, tiled backsplash, wooden floor and furniture behind Forest.
    header("КУХНЯ",0xE6B3,Ink);
    frame.fillRect(0,32,Width,113,0xE7BB);
    for(int y=40;y<145;y+=20) frame.drawFastHLine(0,y,Width,0xCE57);
    for(int x=0;x<Width;x+=24) frame.drawFastVLine(x,32,113,0xCE57);
    frame.fillRect(0,145,Width,75,0xBB8B);
    frame.drawFastHLine(0,145,Width,0x8AC6);
    for(int x=0;x<=Width;x+=40) frame.drawLine(120+(x-120)/2,145,x,219,0x9B08);
    // Refrigerator with two doors, handles and a festive magnet.
    frame.fillRoundRect(5,40,59,103,7,0x8CDA);
    frame.fillRoundRect(8,38,53,102,7,0xEF9F);
    frame.drawFastHLine(8,77,53,0xA5D7);
    frame.fillRoundRect(50,53,5,16,2,0x6B6D);
    frame.fillRoundRect(50,86,5,22,2,0x6B6D);
    frame.fillRect(18,53,15,12,Snow); snowflake(25,59,4,0x24B7);
    // Window above the counter with a view of snowy firs.
    frame.fillRoundRect(76,38,63,52,5,0x8AC6);
    frame.fillRect(80,42,55,43,Sky);
    frame.fillCircle(123,51,5,0xFDF0);
    frame.fillRect(80,70,55,15,Ice); pine(92,81,25); pine(124,83,24);
    frame.drawFastVLine(107,42,43,0x8AC6);
    frame.drawFastHLine(80,62,55,0x8AC6);
    // Cupboard, countertop, sink and taps.
    frame.fillRoundRect(155,40,78,36,4,0xD5A9);
    frame.drawFastVLine(194,40,36,0xA468);
    frame.fillCircle(185,59,2,Ink); frame.fillCircle(203,59,2,Ink);
    frame.fillRect(148,103,92,42,0xA64A);
    frame.fillRect(153,111,39,30,0xCEA9); frame.fillRect(195,111,45,30,0xCEA9);
    frame.drawFastHLine(148,110,92,0x7154);
    frame.fillRoundRect(145,99,95,11,3,0x8454);
    frame.fillEllipse(207,103,19,4,0xBDF7);
    frame.drawLine(207,101,207,87,0x6B6D);
    frame.drawLine(207,87,217,87,0x6B6D);
    frame.drawFastVLine(217,87,4,0x6B6D);
    // Fish near Forest and water farther away. The empty plate remains during feeding.
    frame.fillEllipse(103,186,58,14,0xA548);
    const uint32_t feedElapsed=feeding ? now-feedAt : 0;
    bool mouthOpen=feeding && feedElapsed>=FeedFlight/2 && feedElapsed<FeedDuration-80;
    petDrawX=94; petDrawY=108; blinkClosed=false;
    cat(petDrawX,petDrawY,false,false,mouthOpen);
    frame.fillEllipse(FishX,190,25,7,0x9C91);
    frame.fillEllipse(FishX,185,23,7,0xEFBE);
    frame.fillEllipse(210,160,25,7,0xA548);
    frame.fillRoundRect(188,149,44,15,7,0x34B6);
    frame.fillEllipse(210,150,22,7,0x1B72);
    frame.fillEllipse(210,150,17,4,0x9EFF);
    frame.drawFastHLine(203,149,12,Snow);
    if(!feeding) drawFish(FishX,FishY,30);
    else if(feedElapsed<FeedFlight) {
        float t=feedElapsed/float(FeedFlight);
        float x=FishX+(petDrawX-FishX)*t;
        float y=FishY+(petDrawY+21-FishY)*t-22*sinf(PI*t);
        drawFish(int(x),int(y),max(6,int(30*(1-t))));
    }
    frame.fillRoundRect(3,199,234,18,7,0xEF7D);
    meter(203,"СЫТОСТЬ",pet.full,Green);
    footer("LEFT: MENU  RIGHT: FEED",Night,Snow);
}
void drawKitchen() { drawKitchenScene(millis()); presentFrame(); }
void updateFeeding(uint32_t now) {
    if(screen!=Screen::Kitchen || !feeding || now-feedFrameAt<33) return;
    feedFrameAt=now;
    if(now-feedAt>=FeedDuration) {
        feeding=false; drawKitchen(); return;
    }
    drawKitchenScene(now);
    // Only the moving fish, mouth and plate need to be sent to the display.
    presentRect(77,115,126,82);
}
constexpr int SleepX=120,SleepY=51,SleepW=83,SleepH=87;
uint16_t bedroomBase[SleepW*SleepH];
uint32_t sleepAnimationAt=0,sleepStartedAt=0;
void paintSleepZs(uint32_t now) {
    uint16_t *pixels=frame.getBuffer();
    for(int row=0;row<SleepH;++row)
        memcpy(pixels+(SleepY+row)*Width+SleepX,bedroomBase+row*SleepW,SleepW*sizeof(uint16_t));
    uint32_t elapsed=now-sleepStartedAt;
    constexpr uint32_t ZDuration=1800, ZSpacing=600;
    for(int i=0;i<3;++i) {
        if(elapsed<uint32_t(i)*ZSpacing) continue;
        float phase=((elapsed-i*ZSpacing)%ZDuration)/float(ZDuration);
        int x=SleepX+4+int(phase*52), y=SleepY+76-int(phase*53);
        text.setFont(phase<0.35f ? u8g2_font_6x12_t_cyrillic : u8g2_font_10x20_t_cyrillic);
        label(x,y,"Z",phase>0.8f ? Ice : Snow);
    }
    text.setFont(u8g2_font_10x20_t_cyrillic);
}
void updateSleepAnimation(uint32_t now) {
    if(screen!=Screen::Bedroom || !pet.sleeping || now-sleepAnimationAt<70) return;
    sleepAnimationAt=now;
    paintSleepZs(now);
    presentRect(SleepX,SleepY,SleepW,SleepH);
}
void drawBedroom() {
    header("СПАЛЬНЯ",Night,Snow);
    frame.fillRoundRect(151,36,78,64,5,0x6B77);
    frame.fillRect(155,40,70,56,0x1A4D);
    frame.fillCircle(194,54,13,Gold); frame.fillCircle(200,49,11,0x1A4D);
    for(int i=0;i<5;++i) frame.fillCircle(160+(i*19)%62,43+(i*11)%37,1,Snow);
    frame.drawFastVLine(190,40,56,0x6B77); frame.drawFastHLine(155,68,70,0x6B77);
    frame.fillRect(0,145,Width,75,0x333C);
    frame.fillRoundRect(13,103,214,77,12,0x713C);
    frame.fillRoundRect(24,118,192,60,10,0xBCDF);
    frame.fillRoundRect(32,120,54,24,9,0xEF9F);
    drawForest(120,100,pet.sleeping);
    frame.fillRoundRect(21,151,198,30,8,0x4B5F);
    for(int i=0;i<6;++i) snowflake(40+i*32,165,5,Ice);
    const int sleepiness=100-pet.energy;
    const int minutesRemaining=(sleepiness+9)/10;
    frame.fillRoundRect(8,185,224,32,8,0x192F);
    text.setFont(u8g2_font_6x12_t_cyrillic);
    char line[48]; snprintf(line,sizeof(line),"СОНЛИВОСТЬ: %d%%",sleepiness);
    label(15,197,line,Snow);
    frame.drawRoundRect(129,188,95,9,3,Ice);
    frame.fillRect(131,190,91*sleepiness/100,5,0x7DFF);
    if(!sleepiness) snprintf(line,sizeof(line),"ФОРЕСТ ОТДОХНУЛ");
    else snprintf(line,sizeof(line),pet.sleeping ? "СПИТ: ЕЩЁ %d МИН" : "ДО ОТДЫХА: %d МИН",minutesRemaining);
    label(15,211,line,Ice);
    footer("LEFT: MENU  RIGHT: SLEEP/WAKE",Night,Snow);
    uint16_t *pixels=frame.getBuffer();
    for(int row=0;row<SleepH;++row)
        memcpy(bedroomBase+row*SleepW,pixels+(SleepY+row)*Width+SleepX,SleepW*sizeof(uint16_t));
    sleepAnimationAt=sleepStartedAt=millis();
    if(pet.sleeping) paintSleepZs(sleepAnimationAt);
    presentFrame();
}
void star(int x, int y, int outer, int inner, uint16_t colour) {
    for (int i = 0; i < 10; ++i) {
        float a = -PI/2 + i * PI/5, b = a + PI/5;
        int r1 = i % 2 ? inner : outer, r2 = i % 2 ? outer : inner;
        frame.fillTriangle(x,y,x+cosf(a)*r1,y+sinf(a)*r1,x+cosf(b)*r2,y+sinf(b)*r2,colour);
    }
}
void drawNewYear() {
    header("С НОВЫМ ГОДОМ!", Night, Snow);
    clearSnowMasks();
    protectSnowLabel(24,"С НОВЫМ ГОДОМ!",20);
    frame.fillRoundRect(110, 171, 20, 27, 3, 0xA3A6);
    frame.fillTriangle(120, 42, 57, 123, 183, 123, 0x2D6A);
    frame.fillTriangle(120, 75, 43, 155, 197, 155, 0x25C9);
    frame.fillTriangle(120, 103, 29, 181, 211, 181, 0x1D48);
    star(120, 41, 15, 6, Gold);
    constexpr int balls[][2] = {{117,78},{96,103},{145,111},{78,139},{126,143},{160,146},{63,166},{104,168},{150,172},{181,168}};
    constexpr uint16_t colours[] = {0xF800, Gold, 0x7DFF, Pink};
    for (size_t i=0;i<sizeof(balls)/sizeof(balls[0]);++i) {
        frame.fillCircle(balls[i][0], balls[i][1], 6, colours[i%4]);
        frame.fillCircle(balls[i][0]-2, balls[i][1]-2, 1, Snow);
    }
    frame.fillRoundRect(24, 185, 192, 22, 11, Snow);
    frame.fillRect(44, 178, 23, 24, 0xF800); frame.drawFastVLine(55, 178, 24, Gold);
    frame.fillRect(172, 181, 23, 21, 0x7DFF); frame.drawFastVLine(183, 181, 21, Gold);
    footer("LEFT: MENU  RIGHT: AGAIN", Night, Snow);
    protectSnowFooter("LEFT: MENU  RIGHT: AGAIN");
    startSnowScene();
    presentFrame();
}

constexpr int RoadX=40, RoadY=35, RoadW=160, RoadH=181, PlayerY=180;
constexpr int SledWidth=30, SledHeight=32, TrackPeriod=32;
enum class SledRider : uint8_t { Forest, Santa, Snowman, Gifts, Child };
SledRider obstacleRider=SledRider::Santa;
constexpr int laneX[] = {68, 120, 172};
int lane=1, obstacleLane=0, score=0;
float playerX=120.0f, obstacleY=RoadY-SledHeight, roadOffset=0.0f;
struct RoadEvent { bool active=false; int side=0,type=0; float bottom=35.0f; } roadEvent;
int nextEventScore=1, lastEventType=-1, lastDrawnSide=-1, lastDrawnScore=-1;
float eventWait=-1.0f;
bool paused=false, crashed=false;
uint32_t raceAt=0;
constexpr uint32_t FrameInterval=33; // Up to 30 FPS; typical frame only transfers the road
void drawSled(int x,int y,SledRider rider) {
    const bool player=rider==SledRider::Forest;
    uint16_t seat=player ? 0xD147 : rider==SledRider::Santa ? 0xC0C7 :
                  rider==SledRider::Snowman ? 0x34B6 : rider==SledRider::Gifts ? 0x2D6D : 0xA49D;
    uint16_t runner=rider==SledRider::Santa ? Gold : 0x8B47;
    // Viewed from above/front: skis, wooden bars, and raised curved front of the sled.
    frame.fillEllipse(x,y+24,16,6,SnowShadow);
    for(int side : {-1,1}) {
        int ski=x+side*13;
        frame.fillRoundRect(ski-1,y+4,3,26,1,runner);
        frame.drawLine(ski,y+29,ski-side*3,y+31,runner);
        frame.drawLine(ski,y+29,ski,y+26,Ink);
    }
    frame.fillRoundRect(x-11,y+10,22,18,4,0x6844);
    frame.fillRoundRect(x-10,y+11,20,16,3,seat);
    frame.drawFastHLine(x-10,y+25,20,Gold);
    frame.drawFastHLine(x-10,y+27,20,runner);
    if(rider==SledRider::Forest) {
        // A little ginger Forest in the player sled, with big ears and a Santa cap.
        frame.fillEllipse(x,y+20,7,7,Ginger);
        frame.fillTriangle(x-9,y+1,x-10,y+10,x-2,y+7,Ginger);
        frame.fillTriangle(x+9,y+1,x+10,y+10,x+2,y+7,Ginger);
        frame.fillCircle(x,y+10,9,Ginger);
        frame.fillCircle(x-4,y+11,2,0x83C6);
        frame.fillCircle(x+4,y+11,2,0x83C6);
        frame.drawPixel(x-4,y+11,Ink); frame.drawPixel(x+4,y+11,Ink);
        frame.fillTriangle(x-2,y+14,x+2,y+14,x,y+16,Ink);
        frame.fillTriangle(x-5,y+5,x-1,y,x+5,y+5,HatRed);
        frame.drawFastHLine(x-5,y+5,11,Snow);
        frame.fillCircle(x-1,y,1,Snow);
        frame.fillCircle(x-8,y+20,3,Ginger); frame.fillCircle(x+8,y+20,3,Ginger);
    } else if(rider==SledRider::Santa) {
        frame.fillRoundRect(x-8,y+13,16,11,4,HatRed);
        frame.fillCircle(x,y+10,7,0xFF1A);
        frame.fillEllipse(x,y+15,7,5,Snow);
        frame.drawPixel(x-2,y+10,Ink); frame.drawPixel(x+2,y+10,Ink);
        frame.fillTriangle(x-7,y+6,x+1,y,x+7,y+6,HatRed);
        frame.drawFastHLine(x-7,y+6,15,Snow);
        frame.fillCircle(x+1,y,1,Snow);
        frame.fillRect(x-7,y+21,14,2,Ink); frame.fillRect(x-1,y+20,3,4,Gold);
    } else if(rider==SledRider::Snowman) {
        frame.fillCircle(x,y+17,8,Snow); frame.fillCircle(x,y+8,6,Snow);
        frame.fillRect(x-7,y+1,14,3,Ink); frame.fillRect(x-4,y,8,3,Ink);
        frame.drawPixel(x-2,y+7,Ink); frame.drawPixel(x+2,y+7,Ink);
        frame.fillTriangle(x,y+9,x+5,y+10,x,y+12,0xFD24);
        frame.drawFastHLine(x-6,y+14,13,HatRed); frame.fillCircle(x,y+19,1,Ink);
    } else if(rider==SledRider::Gifts) {
        frame.fillRoundRect(x-10,y+6,12,12,2,HatRed);
        frame.fillRoundRect(x+1,y+3,10,14,2,0x7DFF);
        frame.drawFastVLine(x-4,y+6,12,Gold); frame.drawFastHLine(x-10,y+11,12,Gold);
        frame.drawFastVLine(x+5,y+3,14,Snow); frame.drawFastHLine(x+1,y+9,10,Snow);
        frame.fillRect(x-6,y+17,13,6,0xF9B8); frame.drawFastVLine(x,y+17,6,Gold);
    } else {
        frame.fillRoundRect(x-8,y+13,16,11,4,0xB49D);
        frame.fillCircle(x,y+10,8,0xFDE5); frame.fillCircle(x,y+10,6,0xFF1A);
        frame.fillRoundRect(x-8,y+2,16,4,2,0x7DFF); frame.fillCircle(x,y+1,2,Snow);
        frame.drawPixel(x-2,y+10,Ink); frame.drawPixel(x+2,y+10,Ink);
    }
}
void roadsideSnowman(int x,int bottom) {
    frame.fillEllipse(x,bottom,14,4,SnowShadow);
    frame.fillCircle(x,bottom-10,10,Snow);
    frame.fillCircle(x,bottom-24,8,Snow);
    frame.fillRect(x-8,bottom-34,16,3,0x2130);
    frame.fillRoundRect(x-5,bottom-41,10,8,2,0x2130);
    frame.fillCircle(x-3,bottom-26,1,Ink); frame.fillCircle(x+3,bottom-26,1,Ink);
    frame.fillTriangle(x,bottom-24,x+7,bottom-22,x,bottom-20,0xFD24);
    frame.fillRect(x-7,bottom-18,14,3,HatRed);
    frame.drawLine(x-9,bottom-12,x-15,bottom-20,0x9367);
    frame.drawLine(x+9,bottom-12,x+15,bottom-20,0x9367);
    frame.fillCircle(x,bottom-11,1,Ink); frame.fillCircle(x,bottom-5,1,Ink);
}
void roadsideGirl(int x,int bottom) {
    frame.fillEllipse(x,bottom,12,4,SnowShadow);
    frame.fillRect(x-7,bottom-8,5,8,0x6149); frame.fillRect(x+2,bottom-8,5,8,0x6149);
    frame.fillRoundRect(x-9,bottom-30,18,23,5,0xB49D);
    frame.fillCircle(x,bottom-35,9,0xFDE5);
    frame.fillRoundRect(x-9,bottom-43,6,16,3,0xFDE5);
    frame.fillRoundRect(x+3,bottom-43,6,16,3,0xFDE5);
    frame.fillEllipse(x,bottom-34,6,7,0xFF1A);
    frame.fillCircle(x-2,bottom-35,1,Ink); frame.fillCircle(x+2,bottom-35,1,Ink);
    frame.fillRect(x-8,bottom-28,16,3,0xFEC5);
    frame.drawLine(x+9,bottom-25,x+14,bottom-33,0xB49D);
    frame.fillCircle(x+14,bottom-33,3,0xFF1A);
    frame.fillRoundRect(x-8,bottom-45,16,5,2,0x7DFF); frame.fillCircle(x,bottom-46,3,Snow);
}
void roadsideSanta(int x,int bottom) {
    frame.fillEllipse(x,bottom,14,4,SnowShadow);
    frame.fillRoundRect(x-12,bottom-27,24,23,6,HatRed);
    frame.fillRect(x-12,bottom-10,24,4,Ink);
    frame.fillRect(x-3,bottom-11,6,6,Gold);
    frame.fillRect(x-10,bottom-4,10,4,Ink); frame.fillRect(x+1,bottom-4,10,4,Ink);
    frame.fillCircle(x,bottom-32,9,0xFF1A);
    frame.fillCircle(x,bottom-25,9,Snow);
    frame.fillCircle(x-3,bottom-34,1,Ink); frame.fillCircle(x+3,bottom-34,1,Ink);
    frame.fillTriangle(x-10,bottom-37,x+1,bottom-48,x+11,bottom-37,HatRed);
    frame.fillRoundRect(x-11,bottom-39,22,4,2,Snow); frame.fillCircle(x+1,bottom-48,3,Snow);
}
void roadsideDeer(int x,int bottom) {
    const int direction=x<Width/2 ? 1 : -1;
    const int bodyX=x-direction*3, headX=x+direction*9;
    const uint16_t outline=0x5AEB;
    frame.fillEllipse(x,bottom,15,4,SnowShadow);
    for(int leg : {-9,-3,3,9}) {
        frame.fillRoundRect(bodyX+leg-1,bottom-14,4,13,1,outline);
        frame.drawFastVLine(bodyX+leg,bottom-14,10,Snow);
    }
    frame.fillEllipse(bodyX,bottom-17,12,8,outline);
    frame.fillEllipse(bodyX,bottom-17,11,7,Snow);
    frame.fillRoundRect(headX-4,bottom-32,8,19,3,outline);
    frame.fillRoundRect(headX-3,bottom-31,6,17,2,Snow);
    frame.fillEllipse(headX,bottom-31,7,6,outline);
    frame.fillEllipse(headX,bottom-31,6,5,Snow);
    frame.fillTriangle(headX-direction*3,bottom-35,headX-direction*10,bottom-40,headX-direction*7,bottom-32,Snow);
    frame.fillCircle(headX+direction*2,bottom-32,1,Ink);
    frame.fillCircle(headX+direction*6,bottom-29,2,outline);
    // Branched antlers; brown-grey so they remain recognizable at 40 px width.
    for(int side : {-1,1}) {
        int a=headX+side*2,b=headX+side*6;
        frame.drawLine(a,bottom-36,b,bottom-43,outline);
        frame.drawLine(b,bottom-43,b,bottom-49,outline);
        frame.drawLine(b,bottom-43,b+side*3,bottom-46,outline);
        frame.drawLine(b,bottom-43,b-side*3,bottom-46,outline);
    }
    frame.fillCircle(bodyX-direction*12,bottom-20,3,Snow);
}
void updateRoadEvent(float elapsed,float speed) {
    if(roadEvent.active) {
        roadEvent.bottom+=speed*elapsed;
        if(roadEvent.bottom>RoadY+RoadH+48) {
            roadEvent.active=false;
            nextEventScore=score+random(1,3);
            eventWait=-1;
        }
    } else if(score>=nextEventScore) {
        if(eventWait<0) eventWait=0.25f+random(450)/1000.0f;
        eventWait-=elapsed;
        if(eventWait<=0) {
            roadEvent.active=true;
            roadEvent.side=random(2);
            roadEvent.type=lastEventType<0 ? random(5) : (lastEventType+random(1,5))%5;
            lastEventType=roadEvent.type;
            roadEvent.bottom=RoadY;
        }
    }
}
void drawScenery() {
    frame.fillRect(0,RoadY,RoadX,RoadH,Ice);
    frame.fillRect(RoadX+RoadW,RoadY,Width-RoadX-RoadW,RoadH,Ice);
    if(!roadEvent.active) return;
    int x=roadEvent.side==0 ? 20 : 220, bottom=int(roadEvent.bottom);
    switch(roadEvent.type) {
        case 0: pine(x,bottom,46,true); break;
        case 1: roadsideSnowman(x,bottom); break;
        case 2: roadsideGirl(x,bottom); break;
        case 3: roadsideSanta(x,bottom); break;
        case 4: roadsideDeer(x,bottom); break;
    }
}
void drawRace(bool full=false) {
    // Complete scene prepared in RAM, including both moving roadsides.
    drawScenery();
    // A broad white downhill slope rather than a road. Pale ski grooves and moving
    // bands of snow travel towards the player to give a sense of descending the hill.
    frame.fillRect(RoadX,RoadY,RoadW,RoadH,0xEF9F);
    frame.fillRect(RoadX,RoadY,5,RoadH,0x9E3D);
    frame.fillRect(RoadX+RoadW-5,RoadY,5,RoadH,0x9E3D);
    frame.fillTriangle(RoadX,RoadY,RoadX+12,RoadY,RoadX,RoadY+RoadH-1,0xB6FF);
    frame.fillTriangle(RoadX+RoadW-1,RoadY,RoadX+RoadW-13,RoadY,RoadX+RoadW-1,RoadY+RoadH-1,0xB6FF);
    for(int x:laneX) {
        frame.drawFastVLine(x-12,RoadY,RoadH,0xD69D);
        frame.drawFastVLine(x+12,RoadY,RoadH,0xD69D);
    }
    for(int y=RoadY-TrackPeriod+int(roadOffset);y<RoadY+RoadH;y+=TrackPeriod) {
        int top=max(y,RoadY),bottom=min(y+7,RoadY+RoadH);
        if(bottom>top) {
            // Oblique snow ripples at the edges and in the gaps between lanes.
            frame.fillRect(RoadX+6,top,9,bottom-top,0xDE9F);
            frame.fillRect(RoadX+RoadW-15,top,9,bottom-top,0xDE9F);
            frame.fillRect(91,top,5,bottom-top,0xD69F);
            frame.fillRect(144,top,5,bottom-top,0xD69F);
        }
        if(y>=RoadY && y+5<RoadY+RoadH) {
            frame.drawLine(RoadX+15,y,RoadX+23,y+5,Snow);
            frame.drawLine(RoadX+RoadW-24,y,RoadX+RoadW-16,y+5,Snow);
        }
    }
    int sledX=int(playerX+0.5f);
    // Short, tapering runner trails behind Forest on the descending slope.
    for(int side : {-1,1}) {
        frame.drawLine(sledX+side*13,PlayerY+8,sledX+side*12,PlayerY-17,0xACDD);
        frame.drawLine(sledX+side*13,PlayerY-1,sledX+side*17,PlayerY-8,Snow);
    }
    drawSled(sledX,PlayerY,SledRider::Forest);
    drawSled(laneX[obstacleLane],int(obstacleY),obstacleRider);
    // Restore the HUD and footer after clipping the moving objects at the scene boundaries.
    frame.fillRect(0,0,Width,RoadY,Night);
    text.setFont(u8g2_font_10x20_t_cyrillic); centered(20,"СПУСК С ГОРЫ",Snow);
    char line[35]; snprintf(line,sizeof(line),"SCORE: %d  BEST %u",score,pet.record);
    text.setFont(u8g2_font_6x12_t_cyrillic); label(8,32,line,Snow);
    frame.fillRect(0,216,Width,24,Night);
    if(paused || crashed) {
        frame.fillRoundRect(44,99,152,42,6,Night);
        text.setFont(u8g2_font_10x20_t_cyrillic); centered(126,crashed ? "СТОЛКНОВЕНИЕ!" : "ПАУЗА",Snow);
    }
    footer(crashed ? "LEFT: MENU  RIGHT: RETRY" : paused ? "LEFT: MENU  DOWN: RESUME" : "LEFT/RIGHT: MOVE  DOWN: PAUSE",Night,Snow);
    int side=roadEvent.active ? roadEvent.side : -1;
    if(full) presentFrame();
    else {
        // Include only the roadside with a moving or just-disappeared event.
        int x=(side==0 || lastDrawnSide==0) ? 0 : RoadX;
        int right=(side==1 || lastDrawnSide==1) ? Width : RoadX+RoadW;
        presentRect(x,RoadY,right-x,RoadH);
        if(score!=lastDrawnScore) presentRect(0,25,Width,10);
    }
    lastDrawnSide=side; lastDrawnScore=score;
}
void resetRace() {
    lane=1; playerX=laneX[lane]; obstacleLane=random(3); obstacleY=RoadY-SledHeight;
    obstacleRider=static_cast<SledRider>(1+random(4));
    roadOffset=0; score=0; paused=false; crashed=false; raceAt=millis();
    roadEvent=RoadEvent{}; nextEventScore=1; lastEventType=-1; eventWait=-1;
    lastDrawnScore=-1; lastDrawnSide=-1;
}
void show(Screen next) {
    if(screen==Screen::Kitchen && next!=screen) feeding=false;
    if (screen == Screen::NewYear && next != screen) stopMusic();
    if ((next == Screen::Kitchen || next == Screen::Race) && pet.sleeping) { pet.sleeping = false; savePet(); }
    screen = next;
    switch (screen) {
        case Screen::Home: drawHome(); break;
        case Screen::Menu: drawMenu(); break;
        case Screen::Kitchen: drawKitchen(); break;
        case Screen::Bedroom: drawBedroom(); break;
        case Screen::Race: resetRace(); drawRace(true); break;
        case Screen::NewYear: drawNewYear(); startMusic(); break;
    }
}
void updateRace(uint32_t now) {
    if (screen != Screen::Race || paused || crashed || now-raceAt < FrameInterval) return;
    float elapsed=min(now-raceAt,100UL)/1000.0f;
    raceAt=now;
    float target=laneX[lane], move=360.0f*elapsed;
    playerX += constrain(target-playerX,-move,move);
    float speed=min(115.0f+score*7.0f,260.0f);
    obstacleY += speed*elapsed;
    roadOffset=fmodf(roadOffset+speed*elapsed,float(TrackPeriod));
    
    if (fabsf(laneX[obstacleLane]-playerX)<SledWidth-2 && obstacleY+SledHeight-2>=PlayerY && obstacleY<=PlayerY+SledHeight-2) {
        crashed=true;
        pet.joy=min(100,pet.joy+score);
        pet.record=max<int>(pet.record,min(score,65535));
        savePet(); beep(350,180);
        drawRace(true);
        return;
    }
    if (obstacleY>=RoadY+RoadH) {
        ++score; obstacleY=RoadY-SledHeight; obstacleLane=random(3);
        int previous=static_cast<int>(obstacleRider)-1;
        obstacleRider=static_cast<SledRider>(1+(previous+random(1,4))%4);
    }
    updateRoadEvent(elapsed,speed);
    drawRace();
}
void onButton(Button button) {
    if (screen == Screen::Home) { beep(850); show(Screen::Menu); return; }
    if (screen == Screen::Menu) {
        if (button == Up || button == Down) { selected=(selected+(button==Up?4:1))%5; beep(880,35); drawMenu(); }
        else if (button == Left) show(Screen::Home);
        else { constexpr Screen destinations[] = {Screen::Kitchen,Screen::Bedroom,Screen::Race,Screen::NewYear,Screen::Home}; show(destinations[selected]); }
        return;
    }
    if (screen == Screen::Race) {
        if (crashed) { if (button==Left) show(Screen::Menu); else if(button==Right) show(Screen::Race); }
        else if (button==Down) { paused=!paused; raceAt=millis(); drawRace(true); }
        else if (paused && button==Left) show(Screen::Menu);
        else if (!paused && (button==Left || button==Right)) { lane=constrain(lane+(button==Left?-1:1),0,2); }
        return;
    }
    if (button == Left) { show(Screen::Menu); return; }
    if (button != Right) return;
    if (screen == Screen::Kitchen) {
        if(feeding) return;
        pet.full=min(100,pet.full+20); pet.joy=min(100,pet.joy+4); savePet();
        feeding=true; feedAt=feedFrameAt=millis(); flashUntil=feedAt+FeedDuration;
        beep(1400,110); drawKitchen();
    } else if (screen == Screen::Bedroom) {
        pet.sleeping=!pet.sleeping; savePet(); beep(pet.sleeping?520:1300,130); drawBedroom();
    } else if (screen == Screen::NewYear) startMusic();
}
void updateButtons(uint32_t now) {
    for (int i=0;i<ButtonCount;++i) {
        auto &b=buttons[i]; bool raw=digitalRead(buttonPins[i])==LOW;
        if (raw!=b.raw) { b.raw=raw; b.changed=now; }
        if (raw!=b.stable && now-b.changed>=30) { b.stable=raw; if(raw) onButton(static_cast<Button>(i)); }
    }
}
void updatePet(uint32_t now) {
    uint32_t seconds=(now-startedTick)/1000;
    if(!seconds) return;
    startedTick += seconds*1000; pet.ageSeconds+=seconds; pet.minuteRemainder+=seconds;
    if (pet.minuteRemainder>=60) {
        uint32_t minutes=pet.minuteRemainder/60; pet.minuteRemainder%=60; pet.minutes+=minutes;
        for(uint32_t i=0;i<minutes;++i) {
            pet.energy=constrain(pet.energy+(pet.sleeping?10:-2),0,100);
            pet.full=max(0,pet.full-5); pet.joy=max(0,pet.joy-5);
        }
        if(screen==Screen::Home) drawHome(); else if(screen==Screen::Kitchen) drawKitchen(); else if(screen==Screen::Bedroom) drawBedroom();
    }
    if(now-lastSave>=300000) savePet();
}
void updateLights(uint32_t now) {
    if(!ledReady) return;
    uint8_t level=0;
    if(screen==Screen::NewYear) level=playing ? (noteIndex%2?220:70) : 40;
    else if(int32_t(flashUntil-now)>0) level=240;
    else if(screen==Screen::Race) level=crashed ? ((now/140)%2?240:0) : (now/100)%8==0?180:20;
    else { uint32_t period=pet.sleeping?2600:1350; uint32_t p=now%period; level=(pet.sleeping?60:180)*min(p,period-p)/(period/2); }
    ledcWrite(LED_PIN,level);
}
void setup() {
    Serial.begin(115200);
    for(int i=0;i<ButtonCount;++i) { pinMode(buttonPins[i],INPUT_PULLUP); buttons[i].raw=buttons[i].stable=digitalRead(buttonPins[i])==LOW; }
    ledReady=ledcAttach(LED_PIN,5000,8); if(ledReady) ledcWrite(LED_PIN,0);
    buzzerReady=ledcAttach(BUZZER_PIN,2000,8); silence();
    SPI.begin(TFT_SCK,-1,TFT_MOSI,-1);
    tft.init(240,240,SPI_MODE3); tft.setSPISpeed(TFT_SPI_HZ); tft.setRotation(3);
    if (!frame.getBuffer()) {
        Serial.println("ERROR: could not allocate RGB565 framebuffer");
        tft.fillScreen(ST77XX_BLACK);
        tft.setTextColor(ST77XX_WHITE); tft.setCursor(8,8); tft.print("Framebuffer allocation failed");
        while(true) delay(1000);
    }
    Serial.printf("Framebuffer: %u bytes; free heap: %lu\n", Width*Height*2, (unsigned long)ESP.getFreeHeap());
    text.begin(frame); text.setFont(u8g2_font_10x20_t_cyrillic);
    loadPet(); startedTick=lastSave=millis(); show(Screen::Home);
    Serial.println("FOREST TAMAGOTCHI NEW YEAR READY");
}
void loop() {
    updateButtons(millis());
    updatePet(millis());
    uint32_t now=millis();
    soundUpdate(now);
    updateRace(now);
    updateSnow(now);
    updateFeeding(now);
    updateSleepAnimation(now);
    updateBlink(now);
    updateLights(now);
    delay(2);
}






