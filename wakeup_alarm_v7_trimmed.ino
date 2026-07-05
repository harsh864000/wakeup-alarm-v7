/*
  Wake-Up Alarm System  v6
  */

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <RTClib.h>
#include <Keypad.h>
#include <EEPROM.h>
#include <avr/pgmspace.h>



#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT  64
#define OLED_RESET     -1
#define OLED_ADDRESS 0x3C

#define SET_TIME   0


#define IR_PIN      10
#define BUZZER_PIN  11

#define MIN_TRANS 40
#define WAVE_SEC  10   // wave hand detection window (seconds)
#define COUNT_SEC 20   // stay-awake countdown duration (seconds)

// ── beep interval controls ────────────────────────────────────
// brutal alarm plays ONLY during WAKE UP and ONCE MORE screens
// after those: simple reminder beep at these intervals
#define BEEP_MATH_MS  500UL  // beep interval during math problems (ms)
#define BEEP_DATE_MS  500UL  // beep interval during date code entry (ms)
#define BEEP_COUNT_S  3       // beep every N seconds during countdown bar



#define EE_MAGIC  0
#define EE_A1_H   1
#define EE_A1_M   2
#define EE_A1_EN  3
#define EE_A2_H   4
#define EE_A2_M   5
#define EE_A2_EN  6
#define EE_MAGIC_V 77

const byte ROWS=4,COLS=4;
char keys[ROWS][COLS] = {
  {'1','2','3','A'},
  {'4','5','6','B'},
  {'7','8','9','C'},
  {'*','0','#','D'}
};

byte rowPins[ROWS] = {9, 8, 7, 6};
byte colPins[COLS] = {5, 4, 3, 2};
Keypad keypad=Keypad(makeKeymap(keys),rowPins,colPins,ROWS,COLS);

Adafruit_SSD1306 display(SCREEN_WIDTH,SCREEN_HEIGHT,&Wire,OLED_RESET);
RTC_DS3231 rtc;

// PROGMEM day names
const char D0[] PROGMEM="SUN"; const char D1[] PROGMEM="MON";
const char D2[] PROGMEM="TUE"; const char D3[] PROGMEM="WED";
const char D4[] PROGMEM="THU"; const char D5[] PROGMEM="FRI";
const char D6[] PROGMEM="SAT";
const char* const daysShort[] PROGMEM={D0,D1,D2,D3,D4,D5,D6};

// PROGMEM math names
const char PN0[] PROGMEM="ADDITION";
const char PN1[] PROGMEM="SUBTRACTION";
const char PN2[] PROGMEM="MULTIPLY";
const char PN3[] PROGMEM="DIVISION";
const char* const pNames[] PROGMEM={PN0,PN1,PN2,PN3};

struct Alarm { uint8_t hour,minute; bool enabled; };
Alarm alarm1,alarm2;
uint8_t a1FiredH=255,a1FiredM=255;
uint8_t a2FiredH=255,a2FiredM=255;
uint8_t activeAlarm=0;

enum SysState:uint8_t {
  ST_NORMAL,
  ST_ALARM_WAIT1,ST_COUNTDOWN1,
  ST_ALARM_WAIT2,ST_COUNTDOWN2,
  ST_MATH,ST_DATE_CODE,ST_GOOD_MORNING,
  ST_MENU,ST_SET_HOUR,ST_SET_MIN,
  ST_STOPWATCH
};
SysState sysState=ST_NORMAL;
uint8_t settingAlarmN=0;

char seqBuf[4]={0,0,0,0};
char digitInput[10]="";
uint8_t digitLen=0,tempHour=0;

// stopwatch
uint32_t swStart=0,swElapsed=0;
bool     swRunning=false;



// ── digit helpers ────────────────────────────────────────────
inline void digitClear()       {digitInput[0]='\0';digitLen=0;}
inline void digitAppend(char c){if(digitLen<9){digitInput[digitLen++]=c;digitInput[digitLen]='\0';}}
inline void digitBackspace()   {if(digitLen>0)digitInput[--digitLen]='\0';}
inline uint8_t digitToInt()    {return (uint8_t)atoi(digitInput);}

// ── EEPROM ───────────────────────────────────────────────────
void saveAlarms(){
  EEPROM.write(EE_MAGIC,EE_MAGIC_V);
  EEPROM.write(EE_A1_H,alarm1.hour);  EEPROM.write(EE_A1_M,alarm1.minute);
  EEPROM.write(EE_A1_EN,alarm1.enabled?1:0);
  EEPROM.write(EE_A2_H,alarm2.hour);  EEPROM.write(EE_A2_M,alarm2.minute);
  EEPROM.write(EE_A2_EN,alarm2.enabled?1:0);
}
void loadAlarms(){
  if(EEPROM.read(EE_MAGIC)!=EE_MAGIC_V){
    alarm1={7,0,false};alarm2={8,0,false};saveAlarms();
  } else {
    alarm1.hour=EEPROM.read(EE_A1_H);alarm1.minute=EEPROM.read(EE_A1_M);
    alarm1.enabled=EEPROM.read(EE_A1_EN)==1;
    alarm2.hour=EEPROM.read(EE_A2_H);alarm2.minute=EEPROM.read(EE_A2_M);
    alarm2.enabled=EEPROM.read(EE_A2_EN)==1;
  }
}

// ── misc helpers ─────────────────────────────────────────────
void keypadEvent(KeypadEvent k){
  if(keypad.getState()==PRESSED) tone(BUZZER_PIN,1200,30);
}
void seedRandom(){randomSeed(analogRead(A0)*(uint32_t)analogRead(A1)+millis());}
#define print2d(n) do{if((n)<10)display.print('0');display.print(n);}while(0)

// ── BRUTAL ALARM — 6-pattern 

// Pattern A: rapid alternating hi-lo siren sweep
const uint16_t _pA[][2] PROGMEM = {
  {3800,40},{1200,40},{4000,35},{1000,35},
  {4200,30},{ 900,30},{4500,25},{ 800,25},
  {4800,20},{ 700,20},{4500,25},{ 900,25},
  {4000,35},{1200,35},{3500,40},{1500,40}
};
// Pattern B: machine-gun rapid fire bursts
const uint16_t _pB[][2] PROGMEM = {
  {4000,15},{0, 8},{4000,15},{0, 8},{4000,15},{0, 8},
  {4000,80},{0,40},{4000,15},{0, 8},{4000,15},{0, 8},
  {4000,15},{0, 8},{4000,15},{0, 8},{4000,200},{0,60}
};
// Pattern C: rising scream sweep
const uint16_t _pC[][2] PROGMEM = {
  {1000,30},{1300,25},{1700,22},{2200,20},
  {2800,18},{3400,15},{4000,12},{4500,10},
  {5000,10},{4500,10},{3800,12},{2800,15},
  {1800,20},{1000,25},{   0,50},
  {5000,10},{4800,10},{4500,10},{4200,10},
  {4000,10},{3800,10},{3500,10},{3200,10},{0,30}
};
// Pattern D: emergency vehicle two-tone warble
const uint16_t _pD[][2] PROGMEM = {
  {960,80},{1280,80},{960,80},{1280,80},
  {960,80},{1280,80},{960,80},{1280,80},{0,30},
  {960,40},{1280,40},{960,40},{1280,40},
  {960,40},{1280,40},{960,40},{1280,40},
  {960,40},{1280,40},{960,40},{1280,40},{0,30}
};
// Pattern E: nuclear whoop then stabs
const uint16_t _pE[][2] PROGMEM = {
  { 500,15},{ 520,14},{ 560,13},{ 620,12},
  { 700,11},{ 800,10},{ 950, 9},{1150, 9},
  {1400, 8},{1700, 8},{2100, 8},{2600, 8},
  {3200, 7},{3900, 7},{4700, 7},{5000, 7},
  {5000,80},{0,20},{5000,80},{0,20},{5000,80},{0,20},{0,80}
};
// Pattern F: irregular unpredictable jabs
const uint16_t _pF[][2] PROGMEM = {
  {4000,100},{0, 20},{3800,30},{0,  5},
  {4200, 30},{0, 60},{4500,200},{0,10},
  {3500, 15},{0,  5},{3500,15},{0,  5},
  {3500, 15},{0,120},{4800,50},{0, 15},
  {4800, 50},{0,  8},{4800,50},{0,400},
  {4000, 15},{0,  5},{4000,15},{0,  5},
  {4000, 15},{0,  5},{4000,15},{0, 60}
};

// Pattern lengths
const uint8_t _pLen[6] PROGMEM = {
  sizeof(_pA)/sizeof(_pA[0]),
  sizeof(_pB)/sizeof(_pB[0]),
  sizeof(_pC)/sizeof(_pC[0]),
  sizeof(_pD)/sizeof(_pD[0]),
  sizeof(_pE)/sizeof(_pE[0]),
  sizeof(_pF)/sizeof(_pF[0])
};

// Pointers array — each entry points to the pattern's first row
// Using (const uint16_t (*)[2]) cast via pgm_read_word
const uint16_t* const _pPtrs[6] PROGMEM = {
  (const uint16_t*)_pA,
  (const uint16_t*)_pB,
  (const uint16_t*)_pC,
  (const uint16_t*)_pD,
  (const uint16_t*)_pE,
  (const uint16_t*)_pF
};

static uint8_t  _alPat  = 0;   // which of the 6 patterns (0-5)
static uint8_t  _alStep = 0;   // step index within current pattern
static uint32_t _alNext = 0;   // millis timestamp for next step

void brutalAlarmTick(){
  uint32_t now = millis();
  if(now < _alNext) return;

  uint8_t patLen = pgm_read_byte(&_pLen[_alPat]);

  // Get pointer to the current pattern array base
  const uint16_t* base = (const uint16_t*)pgm_read_word(&_pPtrs[_alPat]);
  // Each row is 2 uint16_t = 4 bytes; step offset = _alStep*2
  uint16_t freq = pgm_read_word(base + _alStep * 2);
  uint16_t dur  = pgm_read_word(base + _alStep * 2 + 1);

  if(freq == 0) noTone(BUZZER_PIN);
  else          tone(BUZZER_PIN, freq);

  _alNext = now + dur;
  _alStep++;

  if(_alStep >= patLen){
    // Move to next pattern, add brief gap between patterns
    _alStep = 0;
    _alPat  = (_alPat + 1) % 6;
    _alNext = now + dur + 25;   // 25ms gap between patterns
  }
}

// Reset engine to start of pattern A
inline void brutalAlarmReset(){ _alPat=0; _alStep=0; _alNext=0; }
// single short confirmation beep (menu saves etc)
inline void shortBeep(){tone(BUZZER_PIN,1800,120);}

bool checkSecret(char k){
  seqBuf[0]=seqBuf[1];seqBuf[1]=seqBuf[2];seqBuf[2]=k;seqBuf[3]='\0';
  return(seqBuf[0]=='*'&&seqBuf[1]=='*'&&seqBuf[2]=='#');
}

inline void dispStart(){
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
}
inline void hline(uint8_t y){display.drawFastHLine(0,y,128,SSD1306_WHITE);}

// center x: numChars * pixPerChar, display width 128
inline uint8_t cx(uint8_t n,uint8_t pw){uint8_t w=n*pw;return w<128?(128-w)/2:0;}

// print PROGMEM string to display
void dPgm(const char*p){char c;while((c=(char)pgm_read_byte(p++)))display.print(c);}

// build YYYYMMDD -> buf[9]
void buildDateCode(DateTime&dt,char*buf){
  uint16_t yr=dt.year();
  buf[0]='0'+(yr/1000);  buf[1]='0'+(yr/100%10);
  buf[2]='0'+(yr/10%10); buf[3]='0'+(yr%10);
  buf[4]='0'+(dt.month()/10); buf[5]='0'+(dt.month()%10);
  buf[6]='0'+(dt.day()/10);   buf[7]='0'+(dt.day()%10);
  buf[8]='\0';
}

// ── big centered title helper — reused by many screens ───────
// prints one line of size-2 text centered, at given y
void bigLine(const __FlashStringHelper*s,uint8_t len,uint8_t y){
  display.setTextSize(2);
  display.setCursor(cx(len,12),y);
  display.print(s);
}


// ============================================================
//  NORMAL CLOCK  128x64
//  y=1  date + day + temp   (size1)
//  y=13 hline
//  y=15 HH:MM  size3
//  y=42 :SS    size2 right
//  y=55 hline
//  y=57 alarm bar  size1
// ============================================================
void showNormalScreen(DateTime now){
  char date[11];
  uint16_t yr=now.year();
  date[0]='0'+(yr/1000);  date[1]='0'+(yr/100%10);
  date[2]='0'+(yr/10%10); date[3]='0'+(yr%10);
  date[4]='/';
  date[5]='0'+(now.month()/10); date[6]='0'+(now.month()%10);
  date[7]='/';
  date[8]='0'+(now.day()/10);   date[9]='0'+(now.day()%10);
  date[10]='\0';

  // HH:MM
  char hm[6];
  hm[0]='0'+(now.hour()/10);   hm[1]='0'+(now.hour()%10);   hm[2]=':';
  hm[3]='0'+(now.minute()/10); hm[4]='0'+(now.minute()%10); hm[5]='\0';
  // :SS
  char sc[4];
  sc[0]=':'; sc[1]='0'+(now.second()/10); sc[2]='0'+(now.second()%10); sc[3]='\0';

  dispStart();
  display.setCursor(0,1); display.print(date);
  display.setCursor(72,1);
  dPgm((const char*)pgm_read_ptr(&daysShort[now.dayOfTheWeek()]));



  hline(12);
  display.setTextSize(3);
  display.setCursor(cx(12,18),20); display.print(hm);
  display.setTextSize(1);
  display.setCursor(90,42); display.print(sc);
  hline(55);
  display.setTextSize(1);
  display.setCursor(0,57);
  display.print(F("A1:")); print2d(alarm1.hour); display.print(':'); print2d(alarm1.minute);
  display.print(alarm1.enabled?F(" ON  "):F(" --  "));
  display.print(F("A2:")); print2d(alarm2.hour); display.print(':'); print2d(alarm2.minute);
  display.print(alarm2.enabled?F(" ON"):F(" --"));
  display.display();
}


// ============================================================
//  ALARM MENU
// ============================================================
void showAlarmMenu(){
  dispStart();
  display.setCursor(cx(16,6),2); display.print(F("- ALARM SETTINGS -"));
  hline(11);
  // A1
  display.setCursor(2,14); display.print(F("A1:"));
  display.setTextSize(2); print2d(alarm1.hour); display.print(':'); print2d(alarm1.minute);
  display.setTextSize(1);
  display.drawRect(90,13,36,12,SSD1306_WHITE);
  display.setCursor(95,15); display.print(alarm1.enabled?F(" ON "):F(" OFF"));
  // A2
  display.setCursor(2,28); display.print(F("A2:"));
  display.setTextSize(2); print2d(alarm2.hour); display.print(':'); print2d(alarm2.minute);
  display.setTextSize(1);
  display.drawRect(90,27,36,12,SSD1306_WHITE);
  display.setCursor(95,29); display.print(alarm2.enabled?F(" ON "):F(" OFF"));
  hline(42);
  display.setCursor(0,44); display.print(F("1/2=Set  3/4=Tog  #=Exit"));
  display.display();
}


// ============================================================
//  SET HOUR / MINUTE (merged)
// ============================================================
void showSetDigitScreen(bool isHour){
  dispStart();
  display.setCursor(2,3);
  display.print(F("Alarm ")); display.print(settingAlarmN);
  if(isHour) display.print(F("  HOUR (0-23)"));
  else      {display.print(F("  MIN  H=")); print2d(tempHour);}
  hline(13);
  // size4 big digits
  char show[3]={'_','_','\0'};
  if(digitLen>=1) show[0]=digitInput[0];
  if(digitLen>=2) show[1]=digitInput[1];
  display.setTextSize(4);
  display.setCursor(cx(2,24),18); display.print(show);
  display.display();
}


// ============================================================
//  SAVED / TOGGLE / ERROR  (compact)
// ============================================================
void showSaved(uint8_t n,uint8_t h,uint8_t m){
  dispStart();
  display.setCursor(cx(14,6),3);
  display.print(F("Alarm ")); display.print(n); display.print(F(" Saved!"));
  hline(12);
  display.setTextSize(3);
  display.setCursor(cx(5,18),18); print2d(h); display.print(':'); print2d(m);
  display.display();
  tone(BUZZER_PIN,1760,80);delay(100);tone(BUZZER_PIN,2093,150);delay(800);
  noTone(BUZZER_PIN);
}

void showToggle(uint8_t n,bool on){
  dispStart();
  display.setCursor(cx(14,6),6);
  display.print(F("Alarm ")); display.print(n); display.print(F(" is now:"));
  display.setTextSize(4);
  display.setCursor(cx(on?2:3,24),24); display.print(on?F("ON"):F("OFF"));
  display.display();
  tone(BUZZER_PIN,on?2000:500,on?200:350);
  delay(1100);noTone(BUZZER_PIN);
}

void flashError(const __FlashStringHelper*msg){
  dispStart();
  display.drawRoundRect(2,18,124,28,4,SSD1306_WHITE);
  display.setCursor(6,27); display.print(msg);
  display.display();
  tone(BUZZER_PIN,280,600);delay(1100);noTone(BUZZER_PIN);
}


// ============================================================
//  MENU / SET HOUR / SET MIN  handlers
// ============================================================
void handleMenu(){
  showAlarmMenu();
  char k=keypad.getKey(); if(k==NO_KEY) return;
  if(k=='#'){sysState=ST_NORMAL;digitClear();return;}
  if(k=='1'){settingAlarmN=1;digitClear();sysState=ST_SET_HOUR;return;}
  if(k=='2'){settingAlarmN=2;digitClear();sysState=ST_SET_HOUR;return;}
  if(k=='3'){alarm1.enabled=!alarm1.enabled;saveAlarms();showToggle(1,alarm1.enabled);return;}
  if(k=='4'){alarm2.enabled=!alarm2.enabled;saveAlarms();showToggle(2,alarm2.enabled);return;}
}

// shared logic for handleSetHour and handleSetMin to avoid duplication
static void commitAlarm(uint8_t h,uint8_t m){
  Alarm&a=(settingAlarmN==1)?alarm1:alarm2;
  a.hour=h;a.minute=m;a.enabled=true;
  if(settingAlarmN==1){a1FiredH=255;a1FiredM=255;}
  else                {a2FiredH=255;a2FiredM=255;}
  saveAlarms();showSaved(settingAlarmN,h,m);
  digitClear();sysState=ST_MENU;
}

void handleSetHour(){
  showSetDigitScreen(true);
  char k=keypad.getKey(); if(k==NO_KEY) return;
  if(k>='0'&&k<='9'){
    if(digitLen<2) digitAppend(k);
    if(digitLen==2){uint8_t h=digitToInt();if(h>23){flashError(F("Hour: 0 - 23"));digitClear();return;}tempHour=h;digitClear();sysState=ST_SET_MIN;}
    return;
  }
  if(k=='*'){digitBackspace();return;}
  if(k=='#'){if(!digitLen)return;uint8_t h=digitToInt();if(h>23){flashError(F("Hour: 0 - 23"));digitClear();return;}tempHour=h;digitClear();sysState=ST_SET_MIN;}
}

void handleSetMin(){
  showSetDigitScreen(false);
  char k=keypad.getKey(); if(k==NO_KEY) return;
  if(k>='0'&&k<='9'){
    if(digitLen<2) digitAppend(k);
    if(digitLen==2){uint8_t m=digitToInt();if(m>59){flashError(F("Min: 0 - 59"));digitClear();return;}commitAlarm(tempHour,m);}
    return;
  }
  if(k=='*'){digitBackspace();return;}
  if(k=='#'){if(!digitLen)return;uint8_t m=digitToInt();if(m>59){flashError(F("Min: 0 - 59"));digitClear();return;}commitAlarm(tempHour,m);}
}


// ============================================================
//  HAND WAVE DETECTOR
//  beep every BEEP_WAVE (2s), progress bar
// ============================================================
bool detectHandWave(){
  int      trans=0;
  uint8_t  last=digitalRead(IR_PIN);
  uint32_t endMs=millis()+(WAVE_SEC*1000UL);
  // brutal alarm is already running from ST_ALARM_WAIT — do NOT reset here

  while(millis()<endMs){
    brutalAlarmTick();

    uint8_t cur=digitalRead(IR_PIN);
    if(cur!=last){
      trans++;
      last=cur;
      delay(30);
      // ── INSTANT STOP on first confirmed wave ──────────────
      // Enough transitions seen → kill alarm immediately, no waiting
      if(trans>=MIN_TRANS){
        noTone(BUZZER_PIN);
        brutalAlarmReset();
        return true;
      }
    }

    uint32_t rem=endMs-millis();
    uint32_t elapsed=(WAVE_SEC*1000UL)-rem;

    dispStart();
    bigLine(F("WAVE YOUR"),9,4);
    bigLine(F("HAND! :)"),8,24);
    hline(46);
    uint8_t fill=(uint8_t)(elapsed/(WAVE_SEC*1000UL/108UL));
    if(fill>108)fill=108;
    display.drawRect(8,49,112,8,SSD1306_WHITE);
    display.fillRect(9,50,fill,6,SSD1306_WHITE);
    display.setCursor(2,58);
    display.print((uint8_t)(rem/1000));
    display.print(F("s"));
    display.display();
  }
  return false;
}


// ============================================================
//  COUNTDOWN — giant number + progress bar
// ============================================================
void runCountdown(){
  for(int c=COUNT_SEC;c>=0;c--){
    dispStart();
    display.setCursor(cx(10,6),2); display.print(F("STAY AWAKE"));
    hline(12);
    display.setTextSize(4);
    display.setCursor(cx(c>=10?2:1,24),16); display.print(c);
    uint8_t fill=(uint8_t)((uint32_t)c*108/COUNT_SEC);
    hline(52);
    display.drawRect(8,54,112,8,SSD1306_WHITE);
    display.fillRect(9,55,fill,6,SSD1306_WHITE);
    display.display();
    if(c>0&&c%BEEP_COUNT_S==0) tone(BUZZER_PIN,1047,150);
    delay(1000);
  }
}


// ============================================================
//  ALARM WAIT SCREENS
// ============================================================
void showAlarmWaitScreen(uint8_t round){
  dispStart();
  
if(round==1){
  display.setTextSize(3);
  display.setCursor(cx(4,18),5);  display.print(F("WAKE"));
  display.setCursor(cx(3,18),32); display.print(F("UP!"));
  hline(56);
  display.setTextSize(1);
  display.setCursor(2,58);
  display.print(F("A")); display.print(activeAlarm); display.print(F(" wave hand!"));
  } else {
    bigLine(F("ONCE MORE"),9,4);
    hline(24);
    display.setTextSize(1);
    display.setCursor(cx(16,6),34); display.print(F("Wave hand again!"));
  }
  display.display();
}

void showCheatMsg(uint8_t round){
  dispStart();
  bigLine(F("NOT VALID"),9,4);
  hline(24);
  display.setTextSize(1);
  display.setCursor(cx(15,6),34); display.print(F("Wave properly!"));
  display.display();
  tone(BUZZER_PIN,400,500);delay(1800);noTone(BUZZER_PIN);
}


// ============================================================
//  MATH PROBLEM GENERATOR  (no sprintf)
// ============================================================
float generateProblem(uint8_t type,char*qBuf){
  float a,b,ans; char sa[9],sb[9];
  switch(type){
    //Addition
    case 0:
      a=random(100,900)+random(0,100)/100.0f;
      b=random(100,900)+random(0,100)/100.0f; ans=a+b;
      dtostrf(a,6,2,sa);dtostrf(b,6,2,sb);
      strcpy(qBuf,sa);strcat(qBuf,"+");strcat(qBuf,sb);strcat(qBuf,"=?");
      break;
      //Subtraction
    case 1:
      a=random(500,900)+random(0,100)/100.0f;
      b=random(100,499)+random(0,100)/100.0f; ans=a-b;
      dtostrf(a,6,2,sa);dtostrf(b,6,2,sb);
      strcpy(qBuf,sa);strcat(qBuf,"-");strcat(qBuf,sb);strcat(qBuf,"=?");
      break;
      //Multiplication
    case 2:
      a=random(10,99)+random(0,10)/10.0f;
      b=random(10,99)+random(0,10)/10.0f; ans=a*b;
      dtostrf(a,5,1,sa);dtostrf(b,5,1,sb);
      strcpy(qBuf,sa);strcat(qBuf,"x");strcat(qBuf,sb);strcat(qBuf,"=?");
      break;

      //Division
    case 3:{
      int ia=random(100,999),ib=random(10,99);
      ans=(float)ia/ib;
      char tmp[5];
      itoa(ia,qBuf,10);strcat(qBuf,"/");itoa(ib,tmp,10);strcat(qBuf,tmp);strcat(qBuf,"=?");
      break;
      
    }
    default: ans=0;strcpy(qBuf,"0+0=?"); break;
  }
  return ans;
}


// ============================================================
//  MATH ANSWER INPUT  — beep every 5s, size2 answer field
// ============================================================
float getKeypadAnswer(const char*question,uint8_t idx,const char*name){
  char inp[11]; uint8_t inpLen=0; bool hasDot=false; inp[0]='\0';
  uint32_t lastBeep=0;   // simple interval beep — no brutal alarm here

  while(true){
    uint32_t nowMs=millis();
    if(nowMs-lastBeep>=BEEP_MATH_MS){
      tone(BUZZER_PIN,2500,200);   // single short reminder beep
      lastBeep=nowMs;
    }

   dispStart();
display.setTextSize(2);

// find operator position (+, -, x, /)
uint8_t opIdx=0;
for(uint8_t i=0;i<strlen(question);i++){
  char c=question[i];
  if(c=='+'||c=='-'||c=='x'||c=='/'){opIdx=i;break;}
}
// line 1: everything up to and including operator  e.g. "234.56+"
display.setCursor(0,1);
for(uint8_t i=0;i<=opIdx;i++) display.print(question[i]);

// line 2: rest of string  e.g. "789.12=?"
display.setCursor(0,22);
for(uint8_t i=opIdx+1;i<strlen(question);i++) display.print(question[i]);

hline(45);
display.setCursor(2,47); display.print(F(">")); display.print(inp); display.print('_');
display.display();

    char k=keypad.getKey(); if(k==NO_KEY) continue;
    if(k>='0'&&k<='9'){if(inpLen<9){inp[inpLen++]=k;inp[inpLen]='\0';}}
    else if(k=='*'){if(!hasDot&&inpLen>0){inp[inpLen++]='.';inp[inpLen]='\0';hasDot=true;}else{inpLen=0;inp[0]='\0';hasDot=false;}}
    else if(k=='#'){if(inpLen>0&&!(inpLen==1&&inp[0]=='.')) return atof(inp);}
  }
}


// ============================================================
//  MATH CORRECT / WRONG
// ============================================================
void showMathCorrect(uint8_t i,float correct){
  dispStart();
  bigLine(F("CORRECT!"),8,4);
  hline(24);
  char ab[12]; dtostrf(correct,9,(i==3)?3:2,ab);
  display.setTextSize(1);
  display.setCursor(2,28); display.print(F("Ans: ")); display.print(ab);
  if(i<3){
    char nb[13]; strcpy_P(nb,(const char*)pgm_read_ptr(&pNames[i+1]));
    
  } else {
    bigLine(F("ALL DONE"),8,40);
  }
  display.display();
  tone(BUZZER_PIN,1047,80);delay(100);
  tone(BUZZER_PIN,1319,80);delay(100);
  tone(BUZZER_PIN,1568,200);delay(1600);
  noTone(BUZZER_PIN);
}

void showMathWrong(float user,const char*name){
  dispStart();
  bigLine(F("WRONG!"),6,4);
  hline(24);
  display.setTextSize(1);
  char yb[10]; dtostrf(user,7,3,yb);
  display.setCursor(2,28); display.print(F("Yours: ")); display.print(yb);
  display.display();
  tone(BUZZER_PIN,300,600);delay(1800);noTone(BUZZER_PIN);
}


// ============================================================
//  MATH ROUND — 4 problems
// ============================================================
void runMathRound(){
  const float tol[4]={0.01f,0.01f,0.10f,0.001f};

  for(uint8_t i=0;i<3;i++){ ///////////////////////////////// to change number of problems change the i<4,3,2,1
    char nb[13]; strcpy_P(nb,(const char*)pgm_read_ptr(&pNames[i]));
    // intro
    dispStart();
    display.setCursor(2,3); display.print(F("Problem ")); display.print(i+1); display.print(F(" of 4"));
    hline(13);
    display.setTextSize(2);
    display.setCursor(cx((uint8_t)strlen(nb),12),20); display.print(nb);
    display.setTextSize(1);
    display.setCursor(cx(12,6),48); display.print(F("Get ready..."));
    display.display();
    tone(BUZZER_PIN,1047,200);delay(1500);noTone(BUZZER_PIN);

    bool solved=false;
    while(!solved){
      char qBuf[28]; float correct=generateProblem(i,qBuf);
      float user=getKeypadAnswer(qBuf,i,nb);
      float diff=correct-user; if(diff<0)diff=-diff;
      if(diff<=tol[i]){showMathCorrect(i,correct);solved=true;}
      else              showMathWrong(user,nb);
    }
  }
  noTone(BUZZER_PIN);
}


// ============================================================
//  DATE CODE  — type YYYYMMDD then #, beep every 5s
// ============================================================
void runDateCode(){
  DateTime now=rtc.now();
  char code[9]; buildDateCode(now,code);
  digitClear();
  uint32_t lastBeep=0;

  while(true){
    uint32_t nowMs=millis();
    if(nowMs-lastBeep>=BEEP_DATE_MS){
      tone(BUZZER_PIN,2500,200);   // single short reminder beep ------------ change the frequency of beep of maths one 
      lastBeep=nowMs;
    }

    // build display string with underscores
    char show[9];
    for(uint8_t i=0;i<8;i++) show[i]=(i<digitLen)?digitInput[i]:'_';
    show[8]='\0';

    dispStart();
    display.setCursor(cx(12,6),3); display.print(F("FINAL CHECK"));
    hline(13);
    display.setTextSize(2);
    display.setCursor(cx(8,12),40); display.print(show);
    display.display();

    char k=keypad.getKey(); if(k==NO_KEY) continue;
    if(k>='0'&&k<='9'){if(digitLen<8)digitAppend(k);}
    else if(k=='*'){digitBackspace();}
    else if(k=='#'){
      if(digitLen!=8) continue;
      if(strcmp(digitInput,code)==0){noTone(BUZZER_PIN);digitClear();return;}
      // wrong
      noTone(BUZZER_PIN);
      tone(BUZZER_PIN,280,700);delay(2000);noTone(BUZZER_PIN);
      digitClear();
    }
  }
}


// ============================================================
//  SETUP
// ============================================================
void setup(){
  Wire.begin(); delay(200);
  pinMode(IR_PIN,INPUT); pinMode(BUZZER_PIN,OUTPUT);
  digitalWrite(BUZZER_PIN,LOW);
  keypad.setDebounceTime(1);
  keypad.addEventListener(keypadEvent);
  keypad.setHoldTime(300);

  if(!display.begin(SSD1306_SWITCHCAPVCC,OLED_ADDRESS)) while(true);

  // splash
  dispStart();
  

  if(!rtc.begin()){
    dispStart();
    bigLine(F("RTC ERROR"),9,10);
    display.setTextSize(1);
    display.setCursor(cx(18,6),36); display.print(F("Check SDA/SCL"));
    display.display(); while(true);
  }

  if(rtc.lostPower()){
    dispStart();
    display.println(F("RTC lost power!"));
    display.println(F("SET_TIME=1 & re-upload"));
    display.display(); delay(3000);
  }

#if SET_TIME
rtc.adjust(DateTime(F(__DATE__),F(__TIME__)));
#endif

  loadAlarms();

  // startup status
  dispStart();
  
}


// ============================================================
//  MAIN LOOP
// ============================================================
void loop(){
  if(sysState==ST_MENU)     {handleMenu();    return;}
  if(sysState==ST_SET_HOUR) {handleSetHour(); return;}
  if(sysState==ST_SET_MIN)  {handleSetMin();  return;}

  DateTime now=rtc.now();
  uint8_t nowH=now.hour(),nowM=now.minute();


  if(sysState==ST_NORMAL){
    char k=keypad.getKey();
    if(k=='A'){sysState=ST_MENU;digitClear();return;}
    if(k=='B'){swStart=millis();swElapsed=0;swRunning=true;sysState=ST_STOPWATCH;return;}
  }

  if(sysState==ST_NORMAL){
    if(alarm1.enabled&&nowH==alarm1.hour&&nowM==alarm1.minute
       &&!(a1FiredH==nowH&&a1FiredM==nowM)){
      a1FiredH=nowH;a1FiredM=nowM;activeAlarm=1;
      sysState=ST_ALARM_WAIT1;seedRandom();
      for(uint8_t i=0;i<5;i++){tone(BUZZER_PIN,2000,200);delay(300);}
    }
    else if(alarm2.enabled&&nowH==alarm2.hour&&nowM==alarm2.minute
       &&!(a2FiredH==nowH&&a2FiredM==nowM)){
      a2FiredH=nowH;a2FiredM=nowM;activeAlarm=2;
      sysState=ST_ALARM_WAIT1;seedRandom();
      for(uint8_t i=0;i<5;i++){tone(BUZZER_PIN,2000,200);delay(300);}
    }
  }

  switch(sysState){
    case ST_NORMAL:
      showNormalScreen(now); delay(200); break;

    case ST_ALARM_WAIT1:
      brutalAlarmTick();
      showAlarmWaitScreen(1); delay(14);
      if(digitalRead(IR_PIN)==LOW){
        // detectHandWave() now kills the alarm instantly on success
        if(detectHandWave()) sysState=ST_COUNTDOWN1;
        else showCheatMsg(1);
      }
      break;

    case ST_COUNTDOWN1:
      noTone(BUZZER_PIN);runCountdown();sysState=ST_ALARM_WAIT2;brutalAlarmReset(); break;

    case ST_ALARM_WAIT2:
      brutalAlarmTick();
      showAlarmWaitScreen(2); delay(14);
      if(digitalRead(IR_PIN)==LOW){
        // same instant-stop behaviour on second wave too
        if(detectHandWave()) sysState=ST_COUNTDOWN2;
        else showCheatMsg(2);
      }
      break;

    case ST_COUNTDOWN2:
      noTone(BUZZER_PIN);runCountdown();sysState=ST_MATH;brutalAlarmReset(); break;

    case ST_MATH:
      noTone(BUZZER_PIN);   // alarm fully stops before math begins
      runMathRound();
      sysState=ST_DATE_CODE; break;

    case ST_DATE_CODE:
      runDateCode();
      sysState=ST_GOOD_MORNING; break;

    case ST_GOOD_MORNING:
      dispStart();
      display.setTextSize(3);
      display.setCursor(cx(4,18),4);  display.print(F("GOOD"));
      display.setCursor(cx(7,18),26); display.print(F("MORNING"));
      display.setTextSize(1);
      display.setCursor(cx(9,6),56); display.print(F("Great day!"));
      display.display();
      tone(BUZZER_PIN,523,90);delay(110);
      tone(BUZZER_PIN,659,90);delay(110);
      tone(BUZZER_PIN,784,90);delay(110);
      tone(BUZZER_PIN,1047,250);delay(500);
      noTone(BUZZER_PIN);
      delay(4000);
      sysState=ST_NORMAL;
      break;

    case ST_STOPWATCH:{
      // B = stop/resume   # = back to normal
      char k=keypad.getKey();
      if(k=='#'){swRunning=false;sysState=ST_NORMAL;break;}
      if(k=='B'){
        if(swRunning){swElapsed+=millis()-swStart;swRunning=false;}
        else         {swStart=millis();swRunning=true;}
      }
      uint32_t ms=swElapsed+(swRunning?(millis()-swStart):0);
      uint8_t  hh=ms/3600000UL;
      uint8_t  mm=(ms%3600000UL)/60000UL;
      uint8_t  ss=(ms%60000UL)/1000UL;
      uint8_t  cs=(ms%1000UL)/10;
      dispStart();
      display.setCursor(cx(11,6),2);display.print(F("- STOPWATCH -"));
      hline(12);
      display.setTextSize(3);
      // HH:MM:SS centred
      char tbuf[9];
      tbuf[0]='0'+hh/10;tbuf[1]='0'+hh%10;tbuf[2]=':';
      tbuf[3]='0'+mm/10;tbuf[4]='0'+mm%10;tbuf[5]=':';
      tbuf[6]='0'+ss/10;tbuf[7]='0'+ss%10;tbuf[8]='\0';
      display.setCursor(cx(8,18),16);display.print(tbuf);
      // centiseconds smaller
      display.setTextSize(2);
      display.setCursor(cx(3,12),42);display.print('.');
      if(cs<10)display.print('0');display.print(cs);
      display.display();
      delay(20);
      break;
    }

    default: sysState=ST_NORMAL; break;
  }
}
