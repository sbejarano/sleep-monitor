#include <cstdio>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>
#include <algorithm>
#include <cstdlib>
using std::abs;
static uint32_t g_ms = 0;
static uint32_t millis() { return g_ms; }
#define LOW 0
#define HIGH 1
#define LED_BUILTIN 27
#define BEAT_LED 1
static int ledWrites = 0;
static void digitalWrite(int, int) { ledWrites++; }
struct PpgOut { int hr, spo2, conf, spNow, nOk; };   // defined at the top of the sketch
#include "algo.inc"

struct Scen { const char* name; double hr, pulsePP, wander, R, noiseIr, noiseRed, motionRate; double redWanderRatio; };
struct Res { int secs=0, hrSecs=0, spSecs=0; double hrErrMax=0, hrErrSum=0; int spMin=999, spMax=0; double spSum=0; bool clearedOnRemoval=false; int wrongHr=0; };

static Res run(const Scen& sc, unsigned seed, bool verbose) {
  // reset algorithm state
  hrReset(); bpInit=false; bpWarm=0; for(int i=0;i<K;i++){okHist[i]=false;spHist[i]=0;} heldHr=heldSp=0; hIdx=0; hrEstIdx=0; jumpSecs=0; bEnv=0;
  std::mt19937 rng(seed); std::normal_distribution<double> nd(0,1); std::uniform_real_distribution<double> ud(0,1);
  const double DCIR=210000, DCRED=165000;
  const int N=100; uint32_t irBuf[N], redBuf[N]; int head=0, filled=0;
  double phase=0, period=60.0/sc.hr*(1+0.04*nd(rng));
  double motionLeft=0, motionF=1, motionA=0;
  double w1=ud(rng)*6.28, w2=ud(rng)*6.28;
  Res r; int removeAt=150*25, totalSamples=160*25;   // band off at 150 s
  double expectSp = -45.060*sc.R*sc.R + 30.354*sc.R + 94.845; if (expectSp>100) expectSp=100;
  for (int i=1;i<=totalSamples;i++) {
    double t=i/25.0; g_ms=(uint32_t)(t*1000);
    phase += (1/25.0)/period; if (phase>=1){phase-=1; period=60.0/sc.hr*(1+0.04*nd(rng));}
    double ph=phase;
    double shape = -exp(-pow((ph-0.15)/0.07,2)) + 0.25*exp(-pow((ph-0.45)/0.06,2));   // ~1.0 p-p dip
    double breathMod = 1 + (getenv("BM")?atof(getenv("BM")):0.2)*sin(2*M_PI*0.25*t);
    double pulseRel = sc.pulsePP/DCIR * shape * breathMod;            // IR pulse relative to DC
    double wanderRel = (sc.wander*sin(2*M_PI*0.1*t+w1) + 0.5*sc.wander*sin(2*M_PI*0.3*t+w2) + 0.3*sc.wander*sin(2*M_PI*0.45*t))/DCIR;
    double drift = -150*t/DCIR;                                         // slow pressure drift
    if (motionLeft<=0 && ud(rng) < sc.motionRate/25.0) { motionLeft=2+3*ud(rng); motionF=0.7+1.5*ud(rng); motionA=(800+2000*ud(rng))/DCIR; }
    double motionRel=0; if (motionLeft>0){ motionRel=motionA*sin(2*M_PI*motionF*t); motionLeft-=1/25.0; }
    double irv = DCIR*(1+pulseRel+wanderRel+drift+motionRel) + sc.noiseIr*nd(rng);
    double redv = DCRED*(1+sc.R*pulseRel+sc.redWanderRatio*(wanderRel+drift)+motionRel) + sc.noiseRed*nd(rng);
    if (i>removeAt){ irv=900+20*nd(rng); redv=700+20*nd(rng); }       // band off: only ambient light
    uint32_t I=(uint32_t)std::max(0.0,irv), Rd=(uint32_t)std::max(0.0,redv);
    irBuf[head]=I; redBuf[head]=Rd; ppgSample(I,Rd,I>50000); head=(head+1)%N; if(filled<N)filled++;
    if (i%25==0 && filled==N) {
      uint32_t ir[N], red[N]; for(int k=0;k<N;k++){ir[k]=irBuf[(head+k)%N];red[k]=redBuf[(head+k)%N];}
      bool contact = ir[N-1]>50000;
      PpgOut o = ppgSecond(ir,red,N,contact,g_ms/1000);
      int sec=i/25;
      if (verbose && (sec%10==0 || sec>=149)) printf("    t=%3d mot=%.1f hr=%3d sp=%3d conf=%2d spNow=%3d q=%.2f agree=%d R=%.2f pi=%.3f amp=%d\n",sec,g_motion,o.hr,o.spo2,o.conf,o.spNow,g_lastQ,g_agree,g_lastR,g_lastPi,(int)bEnv);
      if (sec>=20 && sec<150) {
        r.secs++;
        if (o.hr){ r.hrSecs++; double e=fabs(o.hr-sc.hr); r.hrErrSum+=e; r.hrErrMax=std::max(r.hrErrMax,e); if(e>0.15*sc.hr) r.wrongHr++; }
        if (o.spo2){ r.spSecs++; r.spMin=std::min(r.spMin,o.spo2); r.spMax=std::max(r.spMax,o.spo2); r.spSum+=o.spo2; }
      }
      if (getenv("DBG") && sec>=20 && sec<150 && ((o.spo2 && o.spo2<90) || (o.hr && fabs(o.hr-sc.hr)>0.15*sc.hr))) printf("  %s seed%u t=%d hr=%d est? q=%.2f agree=%d mot=%.1f sp=%d conf=%d spNow=%d R=%.2f motionLeft=%.1f\n",sc.name,seed,sec,o.hr,g_lastQ,g_agree,g_motion,o.spo2,o.conf,o.spNow,g_lastR,motionLeft);
      if (sec==151) r.clearedOnRemoval = (o.hr==0 && o.spo2==0 && o.conf==0);
    }
  }
  if (verbose) printf("    expected SpO2 %.1f\n", expectSp);
  return r;
}
int main(int argc,char**argv){
  bool verbose = argc>1;
  std::vector<Scen> sc = {
    // name,                 hr, pulsePP, wander, R,   nIr, nRed, motion/s, redWanderRatio
    {"rest, good contact",   62, 300,  300,  0.55, 12, 20, 0.0,  1.0},
    {"rest, Saul-like",      62, 200,  600,  0.60, 15, 25, 0.0,  1.0},
    {"weak pulse",           62, 100,  600,  0.60, 15, 25, 0.0,  1.0},
    {"very weak pulse",      62,  60,  800,  0.60, 15, 25, 0.0,  1.0},
    {"slow HR 48",           48, 200,  600,  0.50, 15, 25, 0.0,  1.0},
    {"fast HR 95",           95, 200,  600,  0.65, 15, 25, 0.0,  1.0},
    {"low SpO2 (R 0.72)",    62, 200,  600,  0.72, 15, 25, 0.0,  1.0},
    {"motion bursts",        62, 200,  600,  0.60, 15, 25, 0.03, 1.0},
    {"big wander 1500",      62, 200, 1500,  0.60, 15, 25, 0.0,  1.0},
    {"Saul still (pi~0.013%)",64, 100,  150,  0.60,  4,  6, 0.0,  1.0},
    {"half Saul's pulse",    64,  50,  150,  0.60,  4,  6, 0.0,  1.0},
    {"Saul still, R 0.70",   64, 100,  150,  0.70,  4,  6, 0.0,  1.0},
    {"Saul still, noisier",  64, 100,  150,  0.60,  6, 10, 0.0,  1.0},
    {"Saul still + motion",  64, 100,  150,  0.60,  4,  6, 0.03, 1.0},
    {"noisy red",            62, 200,  600,  0.60, 15, 60, 0.0,  1.0},
  };
  printf("%-22s %5s %8s %7s %6s %10s %6s %s\n","scenario","HR%","HRerr","HRmax","wrong","SpO2 range","SpO2%","band-off clears");
  for (auto& s: sc) {
    Res tot; int runs=5; double errSum=0; int hrS=0,secs=0,spS=0,wrong=0,spMin=999,spMax=0; bool clr=true; double emax=0;
    for (int k=0;k<runs;k++){ Res r=run(s,100+k,verbose&&k==0&&argv[1][0]==s.name[0]); secs+=r.secs; hrS+=r.hrSecs; spS+=r.spSecs; errSum+=r.hrErrSum; wrong+=r.wrongHr; emax=std::max(emax,r.hrErrMax); if(r.spSecs){spMin=std::min(spMin,r.spMin);spMax=std::max(spMax,r.spMax);} clr=clr&&r.clearedOnRemoval; }
    double expectSp = -45.060*s.R*s.R + 30.354*s.R + 94.845; if(expectSp>100)expectSp=100;
    printf("%-22s %4.0f%% %7.1f %7.1f %6d %4d-%-3d(%3.0f) %5.0f%% %s\n", s.name, 100.0*hrS/secs, hrS?errSum/hrS:0, emax, wrong, spS?spMin:0, spS?spMax:0, expectSp, 100.0*spS/secs, clr?"yes":"NO");
  }
}
