#include <tamtypes.h>
#include <kernel.h>
#include <gsKit.h>
#include <dmaKit.h>
#include <libpad.h>
#include <math.h>
#include <gsTexture.h>
#include "vehicles.h"

#define MAX_NPC 7
/* Traffic retention bounds relative to the chase camera (world units). */
#define TRAFFIC_REAR_LIMIT 300.0f
#define TRAFFIC_FRONT_LIMIT 500.0f
static GSGLOBAL *gs;
static GSTEXTURE materialTex[4];
static u16 materialPixels[4][32*32] __attribute__((aligned(128)));
static char padBuf[256] __attribute__((aligned(64)));
static struct padButtonStatus pad;
static float playerX=0.0f, cameraX=0.0f, cameraYaw=0.0f, cameraManualYaw=0.0f, cameraPitch=0.0f, steeringInput=0.0f;
static float speedKmh=0.0f, roadScroll=0.0f, throttle=0.0f;
static int headlights=0, weather=0, nightMode=0, brakeActive=0;
static u16 previousButtons=0xFFFF;
static int currentVehicle=0, engineStage[VEHICLE_COUNT]={0}, paintIndex=0;
static int hornCount=0, hornWindow=0, raceChallenge=0, raceTarget=-1;
static int upgradeMenu=0, upgradeCredits=3000;
static float creditProgress=0.0f;

typedef struct { float x,z,v; int color,style,model,direction; } TrafficCar;
/* v is each NPC's own road speed in km/h; direction -1 is oncoming traffic. */
static TrafficCar traffic[MAX_NPC]={
 {-1.25f,18,72,0,0,0, 1},{1.25f,29,94,1,1,1, 1},{0,43,68,2,0,2, 1},
 {-2.5f,57,105,3,1,3,1},{2.5f,71,82,4,0,4, 1},{-1.25f,88,115,5,1,5,1},{1.25f,105,62,6,0,6, 1}
};

static u64 col(u8 r,u8 g,u8 b){ return GS_SETREG_RGBAQ(r,g,b,0x80,0); }
static void quad(float a,float b,float c,float d,float e,float f,float g,float h,u64 color){
 gsKit_prim_quad(gs,a,b,c,d,e,f,g,h,2,color);
}
static int project(float x,float y,float z,float *sx,float *sy){
 /* Smooth close chase camera. cameraX follows lane changes; cameraYaw adds
    a small steering look-ahead so the road turns under the player naturally. */
 float focal=345.0f, horizon=(float)gs->Height*.300f;
 float dx=x-cameraX, cy=cosf(cameraYaw), syaw=sinf(cameraYaw);
 float viewX=dx*cy-z*syaw;
 float flatZ=dx*syaw+z*cy;
 float dy=y-2.02f, cp=cosf(cameraPitch), sp=sinf(cameraPitch);
 float viewY=dy*cp-flatZ*sp;
 float viewZ=dy*sp+flatZ*cp;
 if(viewZ<0.85f)return 0;
 *sx=(float)gs->Width*.5f+viewX*focal/viewZ;
 *sy=horizon-viewY*focal/viewZ;
 return 1;
}
static u64 litColor(u64 color,float ax,float ay,float az,
                    float bx,float by,float bz,float cx,float cy,float cz){
 float ux=bx-ax, uy=by-ay, uz=bz-az;
 float vx=cx-ax, vy=cy-ay, vz=cz-az;
 float nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
 float nl=sqrtf(nx*nx+ny*ny+nz*nz), light=0.0f;
 if(nl>0.0001f){
  nx/=nl; ny/=nl; nz/=nl;
  light=fabsf(nx*.34f+ny*.82f+nz*-.46f);
 }
 float shade=.62f+.38f*light;
 if(nightMode)shade*=.78f;
 if(weather==2)shade*=.91f;
 unsigned int r=(unsigned int)(color&255u);
 unsigned int g=(unsigned int)((color>>8)&255u);
 unsigned int b=(unsigned int)((color>>16)&255u);
 r=(unsigned int)(r*shade); g=(unsigned int)(g*shade); b=(unsigned int)(b*shade);
 if(r>255u)r=255u;
 if(g>255u)g=255u;
 if(b>255u)b=255u;
 return col((u8)r,(u8)g,(u8)b);
}
static void face(float ax,float ay,float az,float bx,float by,float bz,
 float cx,float cy,float cz,float dx,float dy,float dz,u64 color){
 float x1,y1,x2,y2,x3,y3,x4,y4;
 if(!project(ax,ay,az,&x1,&y1)||!project(bx,by,bz,&x2,&y2)||
 !project(cx,cy,cz,&x3,&y3)||!project(dx,dy,dz,&x4,&y4))return;
 color=litColor(color,ax,ay,az,bx,by,bz,cx,cy,cz);
 quad(x1,y1,x2,y2,x3,y3,x4,y4,color);
}
/* Four tiny procedural 32x32 material maps: glossy paint, tinted glass,
   rubber grain and brushed metal. Together they occupy only 8 KiB of EE RAM
   and 8 KiB of GS texture memory in CT16 format. */
static void initMaterialTextures(void){
 for(int m=0;m<4;m++){
  for(int y=0;y<32;y++)for(int x=0;x<32;x++){
   int v=31;
   if(m==0){ if(y==5||y==6)v=31; else if(((x*7+y*3)&15)==0)v=28; else v=30; }
   if(m==1){ v=18+(y/4); if((x+y*2)%17<2)v=29; }
   if(m==2){ v=7+((x+y*3)%5); if((x%8)==0)v=12; }
   if(m==3){ v=20+((y%5)*2); if((y%8)==0)v=31; }
   u16 c;
   if(m==1)c=(u16)(8u|((v+2u)<<5)|(v<<10)|0x8000u);
   else if(m==2)c=(u16)(v|(v<<5)|(v<<10)|0x8000u);
   else c=(u16)(v|(v<<5)|(v<<10)|0x8000u);
   materialPixels[m][y*32+x]=c;
  }
  materialTex[m].Width=32; materialTex[m].Height=32;
  materialTex[m].PSM=GS_PSM_CT16;
  materialTex[m].Mem=(u32 *)materialPixels[m];
  materialTex[m].Vram=gsKit_vram_alloc(gs,gsKit_texture_size(32,32,GS_PSM_CT16),GSKIT_ALLOC_USERBUFFER);
  materialTex[m].Filter=GS_FILTER_NEAREST;
  gsKit_texture_upload(gs,&materialTex[m]);
 }
}
static void materialFace(int material,float ax,float ay,float az,
 float bx,float by,float bz,float cx,float cy,float cz,
 float dx,float dy,float dz,u64 color){
 float x1,y1,x2,y2,x3,y3,x4,y4;
 if(!project(ax,ay,az,&x1,&y1)||!project(bx,by,bz,&x2,&y2)||
    !project(cx,cy,cz,&x3,&y3)||!project(dx,dy,dz,&x4,&y4))return;
 gsKit_prim_quad_texture_3d(gs,&materialTex[material],
  x1,y1,0,0,0, x2,y2,0,32,0, x3,y3,0,32,32, x4,y4,0,0,32,color);
}
static u64 trafficColor(int c){
 static const u8 colors[7][3]={{210,210,205},{35,85,160},{175,35,30},{30,30,32},{210,175,35},{115,115,120},{20,125,85}};
 return col(colors[c%7][0],colors[c%7][1],colors[c%7][2]);
}
static void drawCar(float x,float z,float len,float width,u64 body,int model,int player,int tuned){
 /* Per-model polygon body assembly with material groups and directional shading. */
 float half=width*.5f, rear=z, front=z+len;
 float floorY=.10f, beltY=.73f, hoodY=.47f;
 float cabRear=z+len*.28f, cabFront=z+len*.69f;
 float roofY=1.28f, wheelR=.25f;
 const VehicleShape *shape=&VEHICLE_SHAPES[model];
 int hatch=(model==1||model==2); /* Pride 131 is a sedan, not a hatchback. */
 int pickup=(model==9);
 half*=shape->wheelScale;
 cabRear=z+len*shape->cabinRear;
 cabFront=z+len*shape->cabinFront;
 roofY=shape->roofHeight;
 hoodY=shape->hoodHeight;
 beltY=shape->beltHeight;
 float roofHalf=half*shape->cabinWidth;
 u64 tire=col(10,11,13),rubber=col(24,25,27),rim=col(145,150,155);
 u64 glass=col(18+(shape->glassTint/4),35+(shape->glassTint/3),48+(shape->glassTint/2));
 u64 trim=col(shape->trimTone,shape->trimTone+2,shape->trimTone+5),chrome=col(170,175,178);
 u64 red=col(220,30,24),amber=col(245,150,35),white=col(250,235,190);
 unsigned int br=(unsigned int)(body&255u), bg=(unsigned int)((body>>8)&255u), bb=(unsigned int)((body>>16)&255u);
 u64 darkBody=col((u8)(br*.42f),(u8)(bg*.42f),(u8)(bb*.42f));
 u64 bodyHi=col((u8)(br>225?255:br+30),(u8)(bg>225?255:bg+30),(u8)(bb>225?255:bb+30));
 /* Soft ground shadow. */
 face(x-half*1.18f,.015f,rear-.16f,x+half*1.18f,.015f,rear-.16f,
      x+half*1.18f,.015f,front+.18f,x-half*1.18f,.015f,front+.18f,col(28,30,31));
 /* Night-time headlamp cones are projected onto the asphalt. */
 if(player && headlights && nightMode){
  face(x-half*.78f,-1.535f,front+.10f,x-half*.38f,-1.535f,front+.10f,
       x-half*1.55f,-1.535f,front+23.0f,x-half*2.35f,-1.535f,front+23.0f,col(105,103,76));
  face(x+half*.38f,-1.535f,front+.10f,x+half*.78f,-1.535f,front+.10f,
       x+half*2.35f,-1.535f,front+23.0f,x+half*1.55f,-1.535f,front+23.0f,col(105,103,76));
 }
 /* Main body: rocker, doors, hood, rear quarter and bumpers. */
 face(x-half,floorY,rear,x+half,floorY,rear,x+half,beltY,rear,x-half,beltY,rear,body);
 /* Segmented low-poly body shell: eight longitudinal stations create
    a tapered hood, shoulder line, door volume and rear quarter instead of
    one flat rectangular side panel. The profile is shared but scaled by
    each vehicle's dimensions and cabin blueprint. */
 {
  float station[10]={0.00f,.08f,.18f,.30f,.42f,.55f,.68f,.80f,.91f,1.00f};
  float sideWidth[10]={.76f,.88f,.96f,1.00f,.99f,.98f,.96f,.91f,.82f,.70f};
  float sideTop[10]={.56f,.67f,.73f,.75f,.74f,.73f,.72f,.68f,.55f,.42f};
  /* Pride 131: short squared bonnet, upright four-door cabin, short boot. */
  if(model==7){
   const float prideTop[10]={.53f,.61f,.67f,.70f,.71f,.71f,.70f,.67f,.59f,.50f};
   const float prideWidth[10]={.73f,.86f,.94f,.99f,1.00f,.99f,.97f,.92f,.83f,.72f};
   for(int q=0;q<10;q++){sideTop[q]=prideTop[q];sideWidth[q]=prideWidth[q];}
  }
  for(int q=0;q<9;q++){
   float za=rear+len*station[q], zb=rear+len*station[q+1];
   float wa=half*sideWidth[q], wb=half*sideWidth[q+1];
   float ya=floorY+sideTop[q], yb=floorY+sideTop[q+1];
   materialFace(0,x-wa,floorY,za,x-wa,ya,za,x-wb,yb,zb,x-wb,floorY,zb,body);
   materialFace(0,x+wa,floorY,za,x+wa,ya,za,x+wb,yb,zb,x+wb,floorY,zb,body);
  }
 }
 materialFace(0,x-half*.90f,floorY,front+shape->frontNose,x+half*.90f,floorY,front+shape->frontNose,x+half*.82f,hoodY,front-len*.015f,x-half*.82f,hoodY,front-len*.015f,body);
 face(x-half,hoodY,front,x+half,hoodY,front,x+half,beltY,front-len*.20f,x-half,beltY,front-len*.20f,body);
 face(x-half*.96f,floorY+.10f,rear+.10f,x+half*.96f,floorY+.10f,rear+.10f,
      x+half*.96f,floorY+.22f,rear+.10f,x-half*.96f,floorY+.22f,rear+.10f,chrome);
 face(x-half*.96f,floorY+.10f,front-.06f,x+half*.96f,floorY+.10f,front-.06f,
      x+half*.96f,floorY+.23f,front-.06f,x-half*.96f,floorY+.23f,front-.06f,trim);
 /* Roof, windshield, rear glass and side windows. */
 face(x-half*.78f,beltY,cabRear,x+half*.78f,beltY,cabRear,
      x+roofHalf,roofY,cabFront,x-roofHalf,roofY,cabFront,glass);
 face(x-half*.58f,roofY,cabFront,x+half*.58f,roofY,cabFront,
      x+roofHalf*.90f,roofY,cabRear,x-roofHalf*.90f,roofY,cabRear,body);
 face(x-half*.58f,roofY,cabRear,x+half*.52f,roofY,cabRear,
      x+half*.52f,roofY,cabFront,x-half*.58f,roofY,cabFront,glass);
 face(x-half*.80f,beltY,cabRear,x-half*.58f,roofY,cabRear,
      x-half*.58f,roofY,cabFront,x-half*.80f,beltY,cabFront,glass);
 face(x+half*.80f,beltY,cabRear,x+half*.58f,roofY,cabRear,
      x+half*.58f,roofY,cabFront,x+half*.80f,beltY,cabFront,glass);
 /* Window highlights and pillars add depth instead of a single glass slab. */
 for(int side=-1;side<=1;side+=2){
  float sx=x+(float)side*half*.80f;
  face(sx,beltY,cabRear+len*.035f,sx,beltY,cabRear+len*.065f,
       sx*.0f+x+(float)side*roofHalf,roofY,cabRear+len*.065f,
       sx*.0f+x+(float)side*half*.58f,roofY,cabRear+len*.035f,trim);
  face(x+(float)side*half*.80f,beltY,cabFront-len*.06f,
       x+(float)side*half*.80f,beltY,cabFront-len*.025f,
       x+(float)side*half*.58f,roofY,cabFront-len*.025f,
       x+(float)side*half*.58f,roofY,cabFront-len*.06f,trim);
 }
 /* Model-specific rear profile and pickup cargo bed. */
 if(pickup){
  face(x-half*.96f,beltY*.70f,rear+len*.04f,x-half*.96f,beltY*.70f,cabRear,
       x-half*.96f,beltY+.22f,cabRear,x-half*.96f,beltY+.22f,rear+len*.04f,body);
  face(x+half*.96f,beltY*.70f,rear+len*.04f,x+half*.96f,beltY*.70f,cabRear,
       x+half*.96f,beltY+.22f,cabRear,x+half*.96f,beltY+.22f,rear+len*.04f,body);
  face(x-half*.96f,beltY+.22f,rear+len*.04f,x+half*.96f,beltY+.22f,rear+len*.04f,
       x+half*.96f,beltY+.22f,cabRear,x-half*.96f,beltY+.22f,cabRear,trim);
  face(x-half*.82f,beltY*.72f,rear+len*.10f,x+half*.82f,beltY*.72f,rear+len*.10f,
       x+half*.82f,beltY*.72f,cabRear-len*.03f,x-half*.82f,beltY*.72f,cabRear-len*.03f,darkBody);
 }else if(hatch){
  face(x-half*.76f,beltY,cabRear,x+half*.76f,beltY,cabRear,
       x+half*.58f,roofY,cabRear+len*.10f,x-half*.58f,roofY,cabRear+len*.10f,body);
 }else{
  face(x-half*.78f,beltY,rear+len*.04f,x+half*.78f,beltY,rear+len*.04f,
       x+half*.72f,beltY+.08f,cabRear,x-half*.72f,beltY+.08f,cabRear,body);
 }
 /* Hood creases, front grille and lower air intake. */
 face(x-half*.63f,hoodY+.015f,front-.015f,x-half*.56f,hoodY+.015f,front-.015f,
      x-half*.48f,hoodY+.035f,front-len*.13f,x-half*.55f,hoodY+.035f,front-len*.13f,bodyHi);
 face(x+half*.56f,hoodY+.015f,front-.015f,x+half*.63f,hoodY+.015f,front-.015f,
      x+half*.55f,hoodY+.035f,front-len*.13f,x+half*.48f,hoodY+.035f,front-len*.13f,bodyHi);
 face(x-half*.43f,floorY+.30f,front+.045f,x+half*.43f,floorY+.30f,front+.045f,
      x+half*.43f,floorY+.49f,front+.045f,x-half*.43f,floorY+.49f,front+.045f,trim);
 for(int k=0;k<4;k++){
  float gy=floorY+.325f+(float)k*.032f;
  face(x-half*.37f,gy,front+.052f,x+half*.37f,gy,front+.052f,
       x+half*.37f,gy+.012f,front+.052f,x-half*.37f,gy+.012f,front+.052f,chrome);
 }
 face(x-half*.24f,floorY+.16f,front+.05f,x+half*.24f,floorY+.16f,front+.05f,
      x+half*.24f,floorY+.22f,front+.05f,x-half*.24f,floorY+.22f,front+.05f,darkBody);
 /* Pride 131 front fascia: narrow horizontal grille, small center badge,
    and two distinct squared headlamp units rather than generic broad lamps. */
 if(model==7){
  face(x-half*.35f,floorY+.345f,front+.067f,x+half*.35f,floorY+.345f,front+.067f,
       x+half*.35f,floorY+.405f,front+.067f,x-half*.35f,floorY+.405f,front+.067f,col(24,27,29));
  for(int slat=0;slat<3;slat++){
   float gy=floorY+.354f+(float)slat*.017f;
   face(x-half*.31f,gy,front+.072f,x+half*.31f,gy,front+.072f,
        x+half*.31f,gy+.005f,front+.072f,x-half*.31f,gy+.005f,front+.072f,col(145,148,150));
  }
  face(x-half*.075f,floorY+.355f,front+.078f,x+half*.075f,floorY+.355f,front+.078f,
       x+half*.075f,floorY+.395f,front+.078f,x-half*.075f,floorY+.395f,front+.078f,col(190,35,32));
  for(int side=-1;side<=1;side+=2){
   float hx=x+(float)side*half*.70f;
   face(hx-half*.22f,floorY+.34f,front+.073f,hx+half*.22f,floorY+.34f,front+.073f,
        hx+half*.22f,floorY+.48f,front+.073f,hx-half*.22f,floorY+.48f,front+.073f,col(38,42,44));
   face(hx-half*.19f,floorY+.355f,front+.081f,hx+half*.19f,floorY+.355f,front+.081f,
        hx+half*.19f,floorY+.465f,front+.081f,hx-half*.19f,floorY+.465f,front+.081f,col(225,225,205));
  }
  /* Distinct front bonnet edge and visible four-door B-pillar. */
  face(x-half*.72f,hoodY+.045f,front-len*.16f,x+half*.72f,hoodY+.045f,front-len*.16f,
       x+half*.72f,hoodY+.052f,front-len*.155f,x-half*.72f,hoodY+.052f,front-len*.155f,trim);
  for(int side=-1;side<=1;side+=2){
   float px=x+(float)side*half*.805f;
   float pz=rear+len*.505f;
   face(px,beltY,pz,px,beltY,pz+len*.018f,
        x+(float)side*roofHalf,roofY,pz+len*.018f,
        x+(float)side*roofHalf,roofY,pz,trim);
  }
  /* Distinct bonnet edge, rear deck seam and short boot lip. */
  face(x-half*.72f,hoodY+.045f,front-len*.16f,x+half*.72f,hoodY+.045f,front-len*.16f,
       x+half*.72f,hoodY+.052f,front-len*.155f,x-half*.72f,hoodY+.052f,front-len*.155f,trim);
  face(x-half*.66f,beltY*.86f,rear+len*.205f,x+half*.66f,beltY*.86f,rear+len*.205f,
       x+half*.66f,beltY*.87f,rear+len*.215f,x-half*.66f,beltY*.87f,rear+len*.215f,trim);
  face(x-half*.68f,beltY*.88f,rear+len*.055f,x+half*.68f,beltY*.88f,rear+len*.055f,
       x+half*.68f,beltY*.94f,rear+len*.19f,x-half*.68f,beltY*.94f,rear+len*.19f,bodyHi);
  /* Two door shut lines on both sides distinguish the four-door sedan. */
  for(int side=-1;side<=1;side+=2){
   float px=x+(float)side*half*.985f;
   for(int door=0;door<2;door++){
    float dz=rear+len*(door?.51f:.34f);
    face(px,floorY+.31f,dz,px,floorY+.31f,dz+len*.012f,
         px,beltY*.90f,dz+len*.012f,px,beltY*.90f,dz,col(75,76,77));
   }
  }
  /* Separate recessed handles and amber side repeaters make the
     Pride's two-door-per-side layout easier to read at driving distance. */
  for(int side=-1;side<=1;side+=2){
   float px=x+(float)side*half*1.008f;
   for(int door=0;door<2;door++){
    float hz=rear+len*(door?.565f:.395f);
    face(px,floorY+.585f,hz,px,floorY+.585f,hz+len*.055f,
         px,floorY+.625f,hz+len*.055f,px,floorY+.625f,hz,col(38,40,41));
   }
   face(px,floorY+.50f,front-len*.22f,px,floorY+.50f,front-len*.18f,
        px,floorY+.58f,front-len*.18f,px,floorY+.58f,front-len*.22f,col(225,135,35));
  }
  /* Black protective moulding along both doors. */
  for(int side=-1;side<=1;side+=2){
   float px=x+(float)side*half*.985f;
   face(px,floorY+.39f,rear+len*.31f,px,floorY+.39f,front-len*.24f,
        px,floorY+.445f,front-len*.24f,px,floorY+.445f,rear+len*.31f,col(42,43,43));
  }
  /* Separate rear bumper insert and license recess. */
  face(x-half*.73f,floorY+.17f,rear-.061f,x+half*.73f,floorY+.17f,rear-.061f,
       x+half*.73f,floorY+.27f,rear-.061f,x-half*.73f,floorY+.27f,rear-.061f,col(54,56,58));
  face(x-half*.20f,floorY+.31f,rear-.068f,x+half*.20f,floorY+.31f,rear-.068f,
       x+half*.20f,floorY+.37f,rear-.068f,x-half*.20f,floorY+.37f,rear-.068f,col(35,38,40));
 }
 /* Headlights, indicators, fog lamps and rear light clusters. */
 for(int side=-1;side<=1;side+=2){
  float sx=x+(float)side*half;
  face(sx-half*.88f,floorY+.28f,front+.055f,sx-half*.48f,floorY+.28f,front+.055f,
       sx-half*.48f,floorY+.43f,front+.055f,sx-half*.88f,floorY+.43f,front+.055f,white);
  face(sx-half*.88f,floorY+.25f,front+.058f,sx-half*.79f,floorY+.25f,front+.058f,
       sx-half*.79f,floorY+.31f,front+.058f,sx-half*.88f,floorY+.31f,front+.058f,amber);
  face(sx-half*.91f,floorY+.30f,rear-.055f,sx-half*.53f,floorY+.30f,rear-.055f,
       sx-half*.53f,floorY+.57f,rear-.055f,sx-half*.91f,floorY+.57f,rear-.055f,red);
  face(sx-half*.89f,floorY+.12f,rear-.058f,sx-half*.76f,floorY+.12f,rear-.058f,
       sx-half*.76f,floorY+.24f,rear-.058f,sx-half*.89f,floorY+.24f,rear-.058f,amber);
  face(sx-half*.30f,floorY+.13f,front+.06f,sx-half*.18f,floorY+.13f,front+.06f,
       sx-half*.18f,floorY+.22f,front+.06f,sx-half*.30f,floorY+.22f,front+.06f,white);
 }
 /* Pride 131 rear signature: two-piece rectangular tail lamps,
    a dark trunk garnish, centered plate recess and a left fuel flap.
    These are drawn after the generic lamps so the rear reads as a 131
    from the actual chase-camera angle, not just from the front. */
 if(model==7){
  for(int side=-1;side<=1;side+=2){
   float lx=x+(float)side*half*.72f;
   face(lx-half*.22f,floorY+.285f,rear-.078f,lx+half*.22f,floorY+.285f,rear-.078f,
        lx+half*.22f,floorY+.595f,rear-.078f,lx-half*.22f,floorY+.595f,rear-.078f,col(35,37,38));
   face(lx-half*.19f,floorY+.455f,rear-.085f,lx+half*.19f,floorY+.455f,rear-.085f,
        lx+half*.19f,floorY+.575f,rear-.085f,lx-half*.19f,floorY+.575f,rear-.085f,col(205,38,34));
   face(lx-half*.19f,floorY+.385f,rear-.086f,lx+half*.19f,floorY+.385f,rear-.086f,
        lx+half*.19f,floorY+.445f,rear-.086f,lx-half*.19f,floorY+.445f,rear-.086f,col(225,220,200));
   face(lx-half*.19f,floorY+.30f,rear-.086f,lx+half*.19f,floorY+.30f,rear-.086f,
        lx+half*.19f,floorY+.37f,rear-.086f,lx-half*.19f,floorY+.37f,rear-.086f,col(220,65,35));
  }
  /* Trunk garnish and centered lock/badge. */
  face(x-half*.42f,floorY+.49f,rear-.082f,x+half*.42f,floorY+.49f,rear-.082f,
       x+half*.42f,floorY+.535f,rear-.082f,x-half*.42f,floorY+.535f,rear-.082f,col(42,44,45));
  face(x-half*.07f,floorY+.505f,rear-.088f,x+half*.07f,floorY+.505f,rear-.088f,
       x+half*.07f,floorY+.53f,rear-.088f,x-half*.07f,floorY+.53f,rear-.088f,col(190,40,35));
  /* Fuel filler flap on the left rear quarter panel. */
  face(x-half*1.006f,floorY+.48f,rear+len*.17f,
       x-half*1.006f,floorY+.48f,rear+len*.23f,
       x-half*1.006f,floorY+.58f,rear+len*.23f,
       x-half*1.006f,floorY+.58f,rear+len*.17f,col(95,98,99));
 }
 /* Four tires with sidewalls, hub rings and center caps. */
 for(int side=-1;side<=1;side+=2){
  float wx=x+(float)side*(half+.045f);
  for(int axle=0;axle<2;axle++){
   float wz=axle?front-len*.22f:rear+len*.23f;
   float wr=wheelR*shape->wheelScale;
   /* Faceted circular tyre and alloy rim instead of rectangular wheels. */
   {
    float cy=floorY+.20f*shape->wheelScale;
    float outer=.235f*shape->wheelScale, inner=.135f*shape->wheelScale;
    for(int seg=0;seg<8;seg++){
     float a0=(float)seg*.785398163f, a1=(float)(seg+1)*.785398163f;
     float ox0=wx+cosf(a0)*outer, oy0=cy+sinf(a0)*outer;
     float ox1=wx+cosf(a1)*outer, oy1=cy+sinf(a1)*outer;
     float ix0=wx+cosf(a0)*inner, iy0=cy+sinf(a0)*inner;
     float ix1=wx+cosf(a1)*inner, iy1=cy+sinf(a1)*inner;
     face(ox0,oy0,wz-wr-.025f,ox1,oy1,wz-wr-.025f,
          ix1,iy1,wz-wr-.025f,ix0,iy0,wz-wr-.025f,seg%2?rubber:tire);
     face(ix0,iy0,wz-wr-.045f,ix1,iy1,wz-wr-.045f,
          wx+cosf(a1)*inner*.48f,cy+sinf(a1)*inner*.48f,wz-wr-.045f,
          wx+cosf(a0)*inner*.48f,cy+sinf(a0)*inner*.48f,wz-wr-.045f,rim);
    }
    face(wx-.035f,cy-.035f,wz-wr-.055f,wx+.035f,cy-.035f,wz-wr-.055f,
         wx+.035f,cy+.035f,wz-wr-.055f,wx-.035f,cy+.035f,wz-wr-.055f,chrome);
   }
  }
  /* Side skirt, door shut lines, handles, mirror and mud flap. */
  float sx=x+(float)side*half;
  face(sx,floorY+.12f,rear+len*.28f,sx,floorY+.12f,front-len*.18f,
       sx,floorY+.20f,front-len*.18f,sx,floorY+.20f,rear+len*.28f,trim);
  face(sx,beltY*.40f,rear+len*.43f,sx,beltY*.40f,rear+len*.46f,
       sx,beltY*.88f,rear+len*.46f,sx,beltY*.88f,rear+len*.43f,trim);
  face(sx,beltY*.77f,rear+len*.50f,sx,beltY*.77f,rear+len*.57f,
       sx,beltY*.82f,rear+len*.57f,sx,beltY*.82f,rear+len*.50f,chrome);
  face(sx,beltY-.03f,cabFront-.08f,sx+(float)side*.11f,beltY-.03f,cabFront-.08f,
       sx+(float)side*.11f,beltY+.07f,cabFront-.08f,sx,beltY+.07f,cabFront-.08f,trim);
  face(sx,floorY+.03f,rear+len*.16f,sx,floorY+.03f,rear+len*.24f,
       sx,floorY+.15f,rear+len*.24f,sx,floorY+.15f,rear+len*.16f,darkBody);
 }
 /* Paint-highlight ridges, model-specific rear deck and bumper surfaces. */
 face(x-half*.72f,beltY*.78f,rear+len*.30f,
      x-half*.70f,beltY*.78f,front-len*.20f,
      x-half*.69f,beltY*.82f,front-len*.20f,
      x-half*.71f,beltY*.82f,rear+len*.30f,bodyHi);
 face(x+half*.72f,beltY*.78f,rear+len*.30f,
      x+half*.70f,beltY*.78f,front-len*.20f,
      x+half*.69f,beltY*.82f,front-len*.20f,
      x+half*.71f,beltY*.82f,rear+len*.30f,bodyHi);
 if(!pickup){
  face(x-half*.72f,shape->rearDeckHeight,rear+len*.035f,
       x+half*.72f,shape->rearDeckHeight,rear+len*.035f,
       x+half*.70f,beltY,rear+len*.22f,
       x-half*.70f,beltY,rear+len*.22f,body);
 }
 /* Front and rear registration plates, exhaust, spoiler/roof antenna. */
 face(x-half*.22f,floorY+.25f,front+.065f,x+half*.22f,floorY+.25f,front+.065f,
      x+half*.22f,floorY+.31f,front+.065f,x-half*.22f,floorY+.31f,front+.065f,col(225,225,215));
 face(x-half*.22f,floorY+.24f,rear-.065f,x+half*.22f,floorY+.24f,rear-.065f,
      x+half*.22f,floorY+.30f,rear-.065f,x-half*.22f,floorY+.30f,rear-.065f,col(225,225,215));
 if(hatch||tuned){
  face(x-half*.70f,roofY+.015f,cabRear+len*.06f,x+half*.70f,roofY+.015f,cabRear+len*.06f,
       x+half*.70f,roofY+.09f,cabRear+len*.06f,x-half*.70f,roofY+.09f,cabRear+len*.06f,trim);
 }
 if(tuned){
  face(x-half*.92f,beltY+.04f,rear+.08f,x+half*.92f,beltY+.04f,rear+.08f,
       x+half*.92f,beltY+.12f,rear+.08f,x-half*.92f,beltY+.12f,rear+.08f,chrome);
  face(x-half*.10f,floorY+.12f,rear-.09f,x+half*.10f,floorY+.12f,rear-.09f,
       x+half*.10f,floorY+.17f,rear-.09f,x-half*.10f,floorY+.17f,rear-.09f,trim);
 }
 (void)player;
}
static void drawRoad(void){
 float horizon=(float)gs->Height*.39f;
 u64 sky=nightMode?col(8,15,30):(weather==2?col(145,155,160):(weather==1?col(80,105,125):col(105,170,205)));
 gsKit_prim_sprite(gs,0,0,(float)gs->Width,horizon,1,sky);
 gsKit_prim_sprite(gs,0,horizon,(float)gs->Width,(float)gs->Height,1,nightMode?col(16,25,19):col(58,105,48));
 /* Broad highway asphalt and gravel shoulders. */
 face(-9.0f,-1.62f,3,9.0f,-1.62f,3,9.0f,-1.62f,520,-9.0f,-1.62f,520,col(57,59,62));
 face(-9.7f,-1.62f,3,-9.0f,-1.62f,3,-9.0f,-1.62f,520,-9.7f,-1.62f,520,col(112,108,94));
 face(9.0f,-1.62f,3,9.7f,-1.62f,3,9.7f,-1.62f,520,9.0f,-1.62f,520,col(112,108,94));
 face(-8.35f,-1.57f,3,-8.22f,-1.57f,3,-8.22f,-1.57f,520,-8.35f,-1.57f,520,col(235,230,210));
 face(8.22f,-1.57f,3,8.35f,-1.57f,3,8.35f,-1.57f,520,8.22f,-1.57f,520,col(235,230,210));
 for(int i=0;i<70;i++){
  float z=4.0f+(float)i*7.35f-roadScroll;
  while(z<3.5f)z+=514.5f;
  while(z>520.0f)z-=514.5f;
  for(int lane=-1;lane<=1;lane+=2){
   float lx=(float)lane*2.75f;
   face(lx-.075f,-1.565f,z,lx+.075f,-1.565f,z,lx+.075f,-1.565f,z+4.25f,lx-.075f,-1.565f,z+4.25f,col(238,237,222));
  }
  for(int side=-1;side<=1;side+=2){
   float lx=(float)side*.12f;
   face(lx-.045f,-1.56f,z,lx+.045f,-1.56f,z,lx+.045f,-1.56f,z+4.25f,lx-.045f,-1.56f,z+4.25f,col(238,190,48));
   float gx=(float)side*9.35f;
   face(gx-.035f,-1.48f,z,gx+.035f,-1.48f,z,gx+.035f,-.45f,z,gx-.035f,-.45f,z,col(125,130,132));
   face(gx-.06f,-.62f,z,gx+.06f,-.62f,z,gx+.06f,-.38f,z+6.0f,gx-.06f,-.38f,z+6.0f,col(165,170,172));
  }
 }
 /* Raised sidewalks along both sides of the boulevard. */
 for(int side=-1;side<=1;side+=2){
  float edge=(float)side;
  face(edge*9.72f,-1.58f,3.0f,edge*11.75f,-1.58f,3.0f,
       edge*11.75f,-1.58f,520.0f,edge*9.72f,-1.58f,520.0f,col(145,143,132));
  face(edge*9.72f,-1.48f,3.0f,edge*9.88f,-1.48f,3.0f,
       edge*9.88f,-1.48f,520.0f,edge*9.72f,-1.48f,520.0f,col(205,198,177));
 }
 /* Repeating roadside scenery: utility poles, trees and distant buildings. */
 for(int i=0;i<20;i++){
  float z=10.0f+(float)i*25.5f-roadScroll*1.35f;
  while(z<5.0f)z+=510.0f;
  while(z>520.0f)z-=510.0f;
  for(int side=-1;side<=1;side+=2){
   float sx=(float)side*(12.0f+(float)(i%3)*1.2f);
   /* Tree trunk and layered crown, set beyond the guardrail. */
   face(sx-.16f,-1.55f,z,sx+.16f,-1.55f,z,
        sx+.10f,1.05f,z,sx-.10f,1.05f,z,col(92,66,43));
   face(sx-.95f,.45f,z,sx+.95f,.45f,z,
        sx+.62f,1.75f,z,sx-.62f,1.75f,z,col(35,105,53));
   face(sx-.70f,1.10f,z,sx+.70f,1.10f,z,
        sx+.42f,2.15f,z,sx-.42f,2.15f,z,col(48,128,61));
   /* Tall roadside lamp pole and simple lamp head. */
   float lx=(float)side*10.8f;
   face(lx-.045f,-1.55f,z+4.0f,lx+.045f,-1.55f,z+4.0f,
        lx+.045f,3.5f,z+4.0f,lx-.045f,3.5f,z+4.0f,col(105,110,112));
   face(lx,3.35f,z+4.0f,lx+(float)side*.85f,3.35f,z+4.0f,
        lx+(float)side*.85f,3.48f,z+4.0f,lx,3.48f,z+4.0f,col(125,130,135));
   face(lx+(float)side*.72f,3.30f,z+4.0f,lx+(float)side*.98f,3.30f,z+4.0f,
        lx+(float)side*.98f,3.40f,z+4.0f,lx+(float)side*.72f,3.40f,z+4.0f,
        nightMode?col(245,215,135):col(180,185,175));
  }
  /* Perpendicular neighborhood streets and marked intersections. */
  if((i%5)==0){
   float crossZ=z+9.0f;
   face(-35.0f,-1.605f,crossZ,35.0f,-1.605f,crossZ,
        35.0f,-1.605f,crossZ+7.0f,-35.0f,-1.605f,crossZ+7.0f,col(48,51,55));
   for(int side=-1;side<=1;side+=2){
    float curb=(float)side*9.0f;
    face(curb-.18f,-1.50f,crossZ,curb+.18f,-1.50f,crossZ,
         curb+.18f,-1.50f,crossZ+7.0f,curb-.18f,-1.50f,crossZ+7.0f,col(190,185,170));
   }
   /* Blue neighborhood direction sign at the junction. */
   for(int side=-1;side<=1;side+=2){
    float signX=(float)side*10.6f;
    face(signX-.055f,-1.48f,crossZ+1.0f,signX+.055f,-1.48f,crossZ+1.0f,
         signX+.055f,2.1f,crossZ+1.0f,signX-.055f,2.1f,crossZ+1.0f,col(105,110,112));
    face(signX-.78f,1.42f,crossZ+.92f,signX+.78f,1.42f,crossZ+.92f,
         signX+.78f,1.95f,crossZ+.92f,signX-.78f,1.95f,crossZ+.92f,col(35,83,135));
   }
   for(int stripe=0;stripe<5;stripe++){
    float sx=-6.4f+(float)stripe*3.2f;
    face(sx,-1.545f,crossZ-.65f,sx+1.65f,-1.545f,crossZ-.65f,
         sx+1.65f,-1.545f,crossZ-.12f,sx,-1.545f,crossZ-.12f,col(225,222,207));
   }
  }
  /* Repeated side streets with curbs and broken center markings. */
  if((i%3)==0 && (i%2)!=0)for(int side=-1;side<=1;side+=2){
   float sx=(float)side*10.0f, ex=(float)side*34.0f;
   face(sx,-1.612f,z+12.0f,ex,-1.612f,z+12.0f,
        ex,-1.612f,z+17.5f,sx,-1.612f,z+17.5f,col(51,54,58));
   face(sx,-1.49f,z+11.85f,sx+(float)side*.18f,-1.49f,z+11.85f,
        sx+(float)side*.18f,-1.49f,z+17.65f,sx,-1.49f,z+17.65f,col(190,184,167));
   for(int mark=0;mark<3;mark++){
    float mz=z+12.45f+(float)mark*1.65f, mx=(float)side*19.0f;
    face(mx-.10f,-1.575f,mz,mx+.10f,-1.575f,mz,
         mx+.10f,-1.575f,mz+.72f,mx-.10f,-1.575f,mz+.72f,col(218,210,185));
   }
  }
  /* Dense city blocks with apartments and shops on both sides. */
  if((i%2)==0 && (i%5)!=0)for(int side=-1;side<=1;side+=2){
   float bx=(float)side*(14.2f+(float)((i+(side>0?1:0))%3)*2.0f);
   float bw=2.5f+(float)((i*3+(side>0?1:0))%3)*.65f;
   float bh=3.0f+(float)((i*7+(side>0?2:0))%5)*1.05f;
   float bz=z+5.0f, fz=bz-.08f;
   u64 wall=((i+(side>0?1:0))%4==0)?col(176,157,129):(((i+(side>0?1:0))%4==1)?col(126,139,145):(((i+(side>0?1:0))%4==2)?col(190,184,166):col(116,119,124)));
   face(bx-bw,-1.55f,bz,bx+bw,-1.55f,bz,bx+bw,bh,bz,bx-bw,bh,bz,wall);
   face(bx-bw,bh,bz,bx+bw,bh,bz,bx+bw*.72f,bh+.48f,bz,bx-bw*.72f,bh+.48f,bz,col(75,79,84));
   face(bx-bw*.86f,-.20f,fz,bx+bw*.86f,-.20f,fz,bx+bw*.86f,.42f,fz,bx-bw*.86f,.42f,fz,col(54,65,72));
   face(bx-.34f,-1.30f,fz-.02f,bx+.34f,-1.30f,fz-.02f,bx+.34f,-.28f,fz-.02f,bx-.34f,-.28f,fz-.02f,col(45,53,58));
   for(int floor=0;floor<3;floor++)for(int win=0;win<3;win++){
    float wy=.72f+(float)floor*.91f, wx=bx-bw*.70f+(float)win*bw*.70f;
    if(wy>bh-.35f)continue;
    face(wx,wy,fz-.025f,wx+.48f,wy,fz-.025f,wx+.48f,wy+.48f,fz-.025f,wx,wy+.48f,fz-.025f,(floor+win+i)%3==0?col(170,194,202):col(50,82,103));
   }
   if((i%4)==0)face(bx-bw*.76f,1.65f,fz-.18f,bx+bw*.76f,1.65f,fz-.18f,bx+bw*.76f,1.76f,fz-.18f,bx-bw*.76f,1.76f,fz-.18f,col(115,119,122));
   /* Shop awnings and entrance frames break up repeated apartment fronts. */
   if((i%2)==0){
    u64 awning=(i%4==0)?col(155,42,34):((i%4==2)?col(42,82,125):col(165,135,55));
    face(bx-bw*.82f,.48f,fz-.10f,bx+bw*.82f,.48f,fz-.10f,
         bx+bw*.82f,.64f,fz-.10f,bx-bw*.82f,.64f,fz-.10f,awning);
    face(bx-bw*.22f,-1.30f,fz-.07f,bx+bw*.22f,-1.30f,fz-.07f,
         bx+bw*.22f,-.12f,fz-.07f,bx-bw*.22f,-.12f,fz-.07f,col(80,91,96));
   }
   if(bh>4.0f)for(int balcony=0;balcony<2;balcony++){
    float by=1.48f+(float)balcony*1.25f;
    if(by>bh-.35f)continue;
    face(bx-bw*.78f,by,fz-.13f,bx+bw*.78f,by,fz-.13f,
         bx+bw*.78f,by+.055f,fz-.13f,bx-bw*.78f,by+.055f,fz-.13f,col(95,99,101));
    for(int rail=0;rail<4;rail++){
     float rx=bx-bw*.72f+(float)rail*bw*.48f;
     face(rx,by,fz-.14f,rx+.035f,by,fz-.14f,
          rx+.035f,by+.34f,fz-.14f,rx,by+.34f,fz-.14f,col(125,130,132));
    }
   }
  }
  /* Small side-road branches lead into the blocks. */
  if((i%7)==0)for(int side=-1;side<=1;side+=2){
   float sx=(float)side*17.0f;
   face(sx,-1.61f,z,sx+(float)side*13.0f,-1.61f,z,sx+(float)side*13.0f,-1.61f,z+10.0f,sx,-1.61f,z+10.0f,col(52,55,58));
  }
 }
 /* Shoulder rumble strips and reflective road studs. */
 for(int i=0;i<70;i++){
  float z=3.0f+(float)i*7.2f-roadScroll;
  while(z<3.0f)z+=504.0f;
  while(z>520.0f)z-=504.0f;
  for(int side=-1;side<=1;side+=2){
   float sx=(float)side*8.05f;
   face(sx-.10f,-1.545f,z,sx+.10f,-1.545f,z,
        sx+.10f,-1.545f,z+1.7f,sx-.10f,-1.545f,z+1.7f,col(205,205,190));
  }
 }
 if(weather==1)for(int r=0;r<24;r++){
  float rx=(float)((r*37+(int)(roadScroll*90))%620);
  float ry=(float)((r*53+(int)(roadScroll*170))%430);
  gsKit_prim_sprite(gs,rx,ry,rx+1.0f,ry+9.0f,1,col(170,195,215));
 }
 if(weather==2)gsKit_prim_sprite(gs,0,horizon+55,(float)gs->Width,horizon+125,1,col(190,195,195));
}

/* Tiny 5x7 bitmap font used by the vehicle-selection screen. */
static const unsigned char FONT5X7[37][5]={
 {0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},
 {0x3e,0x41,0x41,0x41,0x22},{0x7f,0x41,0x41,0x22,0x1c},
 {0x7f,0x49,0x49,0x49,0x41},{0x7f,0x09,0x09,0x09,0x01},
 {0x3e,0x41,0x49,0x49,0x7a},{0x7f,0x08,0x08,0x08,0x7f},
 {0x00,0x41,0x7f,0x41,0x00},{0x20,0x40,0x41,0x3f,0x01},
 {0x7f,0x08,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},
 {0x7f,0x02,0x0c,0x02,0x7f},{0x7f,0x04,0x08,0x10,0x7f},
 {0x3e,0x41,0x41,0x41,0x3e},{0x7f,0x09,0x09,0x09,0x06},
 {0x3e,0x41,0x51,0x21,0x5e},{0x7f,0x09,0x19,0x29,0x46},
 {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7f,0x01,0x01},
 {0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},
 {0x3f,0x40,0x38,0x40,0x3f},{0x63,0x14,0x08,0x14,0x63},
 {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},
 {0x3e,0x51,0x49,0x45,0x3e},{0x00,0x42,0x7f,0x40,0x00},
 {0x62,0x51,0x49,0x49,0x46},{0x22,0x49,0x49,0x49,0x36},
 {0x18,0x14,0x12,0x7f,0x10},{0x2f,0x49,0x49,0x49,0x31},
 {0x3e,0x49,0x49,0x49,0x32},{0x01,0x71,0x09,0x05,0x03},
 {0x36,0x49,0x49,0x49,0x36},{0x26,0x49,0x49,0x49,0x3e},
 {0x00,0x00,0x00,0x00,0x00}
};
static int fontIndex(char c){
 if(c>='a'&&c<='z')c=(char)(c-'a'+'A');
 if(c>='A'&&c<='Z')return c-'A';
 if(c>='0'&&c<='9')return 26+c-'0';
 return 36;
}
static void drawText(float x,float y,const char *str,float scale,u64 color){
 for(;*str;str++,x+=6.0f*scale){
  int g=fontIndex(*str);
  for(int coln=0;coln<5;coln++)for(int row=0;row<7;row++)
   if(FONT5X7[g][coln]&(1u<<row))
    gsKit_prim_sprite(gs,x+coln*scale,y+row*scale,
      x+(coln+1)*scale,y+(row+1)*scale,1,color);
 }
}
static int selectionMenu=1;
static void drawSelectionMenu(void){
 float w=(float)gs->Width,h=(float)gs->Height;
 gsKit_prim_sprite(gs,0,0,w,h,1,col(9,13,22));
 gsKit_prim_sprite(gs,0,0,w,54,1,col(20,30,46));
 drawText(22,18,"IRAN ROAD",3.0f,col(245,190,55));
 drawText(w-205,23,"SELECT YOUR CAR",1.35f,col(210,220,230));
 /* Two-column garage list: all ten cars, including Pride, are selectable. */
 for(int i=0;i<VEHICLE_COUNT;i++){
  int cx=i%2, cy=i/2;
  float x=22.0f+(float)cx*(w*.245f), y=78.0f+(float)cy*65.0f;
  u64 panel=(i==currentVehicle)?col(115,66,24):col(28,38,53);
  gsKit_prim_sprite(gs,x,y,x+w*.225f,y+49,1,panel);
  gsKit_prim_sprite(gs,x+5,y+5,x+11,y+44,1,
    (i==currentVehicle)?col(255,190,45):col(75,95,115));
  drawText(x+19,y+18,VEHICLES[i].name,1.35f,
    (i==currentVehicle)?col(255,235,180):col(215,225,235));
 }
 /* Large selected-car preview on the right. */
 gsKit_prim_sprite(gs,w*.53f,72,w-18,h-72,1,col(17,25,37));
 drawText(w*.56f,91,VEHICLES[currentVehicle].name,2.1f,col(250,195,65));
 cameraX=0.0f; cameraYaw=0.0f;
 drawCar(0.0f,10.5f,VEHICLES[currentVehicle].length*.72f,
   VEHICLES[currentVehicle].width*.82f,
   col(PAINTS[paintIndex][0],PAINTS[paintIndex][1],PAINTS[paintIndex][2]),
   currentVehicle,1,0);
 drawText(w*.56f,h-77,"LEFT RIGHT CHANGE",1.35f,col(190,205,220));
 drawText(w*.56f,h-52,"CROSS START DRIVE",1.35f,col(255,205,85));
 drawText(22,h-27,"10 VEHICLES  -  PRIDE INCLUDED",1.2f,col(140,165,185));
}

static void drawHud(void){
 float w=(float)gs->Width,h=(float)gs->Height;
 gsKit_prim_sprite(gs,12,h-32,w*.34f,h-13,1,col(18,20,24));
 gsKit_prim_sprite(gs,15,h-29,15+(w*.31f)*(speedKmh/350.0f),h-16,1,speedKmh>250?col(220,65,35):col(235,185,45));
 gsKit_prim_sprite(gs,w-105,12,w-14,35,1,col(18,20,24));
 gsKit_prim_sprite(gs,w-99,18,w-20,29,1,nightMode?col(55,105,180):col(60,155,90));
 if(headlights)gsKit_prim_sprite(gs,w-125,42,w-14,49,1,col(245,225,130));
 if(weather)gsKit_prim_sprite(gs,14,14,60,21,1,col(95,145,205));
 if(raceChallenge)gsKit_prim_sprite(gs,w-125,55,w-14,64,1,raceChallenge==1?col(45,190,90):col(190,65,45));
 if(upgradeMenu){
  gsKit_prim_sprite(gs,w*.27f,h*.24f,w*.73f,h*.72f,1,col(12,15,20));
  gsKit_prim_sprite(gs,w*.30f,h*.30f,w*.70f,h*.34f,1,col(48,54,62));
  for(int n=0;n<ENGINE_UPGRADE_STAGES;n++){
   float x=w*.31f+(float)n*w*.076f;
   gsKit_prim_sprite(gs,x,h*.40f,x+w*.064f,h*.49f,1,n<engineStage[currentVehicle]?col(240,170,35):col(75,82,92));
  }
  gsKit_prim_sprite(gs,w*.31f,h*.56f,w*.69f,h*.60f,1,col(42,45,50));
  gsKit_prim_sprite(gs,w*.31f,h*.56f,w*.31f+(w*.38f)*((float)upgradeCredits/6000.0f),h*.60f,1,col(55,155,95));
  gsKit_prim_sprite(gs,w*.31f,h*.65f,w*.69f,h*.68f,1,col(195,135,35));
 }
}
static void initPad(void){ padInit(0); padPortOpen(0,0,padBuf); }
static void controls(void){
 if(!padRead(0,0,&pad)){ brakeActive=0; throttle=0.0f; steeringInput=0.0f; return; }
 /* R2 accelerates, L2 brakes; left stick steers; right stick moves the camera. */
 brakeActive=(!(pad.btns&PAD_L2));
 u16 pressed=(u16)((~pad.btns)&previousButtons);
 previousButtons=pad.btns;
 if(selectionMenu){
  if(pressed&PAD_LEFT)currentVehicle=(currentVehicle+VEHICLE_COUNT-1)%VEHICLE_COUNT;
  if(pressed&PAD_RIGHT)currentVehicle=(currentVehicle+1)%VEHICLE_COUNT;
  if(pressed&PAD_CROSS){selectionMenu=0;speedKmh=0.0f;throttle=0.0f;}
  brakeActive=0;throttle=0.0f;steeringInput=0.0f;
  return;
 }
 int stick=(int)pad.ljoy_h-128;
 if(stick>-12 && stick<12)stick=0;
 /* Feed actual steering into the chase camera; previously this value stayed
    at zero while the player car moved, so the camera never looked into turns. */
 steeringInput=(float)stick/127.0f;
 int camX=(int)pad.rjoy_h-128, camY=(int)pad.rjoy_v-128;
 if(camX>-14 && camX<14)camX=0;
 if(camY>-14 && camY<14)camY=0;
 cameraManualYaw+=(float)camX/127.0f*.025f;
 cameraPitch+=(float)camY/127.0f*.012f;
 if(cameraManualYaw>0.85f)cameraManualYaw=0.85f;
 if(cameraManualYaw< -0.85f)cameraManualYaw=-0.85f;
 if(cameraPitch>0.38f)cameraPitch=0.38f;
 if(cameraPitch< -0.38f)cameraPitch=-0.38f;
 playerX+=steeringInput*.075f;
 if(playerX< -6.0f)playerX=-6.0f;
 if(playerX>6.0f)playerX=6.0f;
 if(!(pad.btns&PAD_R2))throttle+=.018f;else throttle-=.004f;
 if(brakeActive)throttle=0.0f;
 if(throttle<0)throttle=0;if(throttle>1)throttle=1;
 if(pressed&PAD_SELECT){ currentVehicle=(currentVehicle+1)%VEHICLE_COUNT; speedKmh=0.0f; throttle=0.0f; }
 if(pressed&PAD_START)upgradeMenu=!upgradeMenu;
 if(upgradeMenu){
  throttle=0.0f;
  if(pressed&PAD_CROSS && engineStage[currentVehicle]<ENGINE_UPGRADE_STAGES){
   int cost=500*(engineStage[currentVehicle]+1);
   if(upgradeCredits>=cost){upgradeCredits-=cost;engineStage[currentVehicle]++;}
  }
 }
 if(pressed&PAD_L1)weather=(weather+1)%3;
 if(pressed&PAD_CIRCLE && !upgradeMenu){
  if(hornWindow<=0)hornCount=0;
  hornCount++; hornWindow=55;
  if(hornCount>=3){
   float nearest=10000.0f; raceTarget=-1;
   for(int n=0;n<MAX_NPC;n++){
    if(traffic[n].z>6.0f && traffic[n].z<nearest){nearest=traffic[n].z;raceTarget=n;}
   }
   raceChallenge=(raceTarget>=0 && (traffic[raceTarget].style || (raceTarget%3==0)))?1:2;
   hornCount=0; hornWindow=0;
  }
 }
 if(pressed&PAD_R1)headlights=!headlights;
 if(pressed&PAD_RIGHT)paintIndex=(paintIndex+1)%8;
 if(pressed&PAD_TRIANGLE)nightMode=!nightMode;

}
int main(int argc,char *argv[]){
 (void)argc;(void)argv;
 dmaKit_init(D_CTRL_RELE_OFF,D_CTRL_MFD_OFF,D_CTRL_STS_UNSPEC,D_CTRL_STD_OFF,D_CTRL_RCYC_8,1<<DMA_CHANNEL_GIF);
 dmaKit_chan_init(DMA_CHANNEL_GIF);
 gs=gsKit_init_global();
 gs->Mode=GS_MODE_NTSC;gs->Interlace=GS_INTERLACED;gs->Field=GS_FIELD;
 gs->Width=640;gs->Height=448;gs->PSM=GS_PSM_CT16;gs->PSMZ=GS_PSMZ_16;
 gsKit_init_screen(gs);gsKit_mode_switch(gs,GS_PERSISTENT);gsKit_set_test(gs,GS_ZTEST_OFF);
 initMaterialTextures();
 initPad();
 for(;;){
  controls();
  if(selectionMenu){
   gsKit_clear(gs,col(9,13,22));
   drawSelectionMenu();
   gsKit_queue_exec(gs);gsKit_sync_flip(gs);gsKit_queue_reset(gs->Per_Queue);
   continue;
  }
  /* Camera stays behind the player and eases toward every lane change. */
  cameraX+=(playerX-cameraX)*.22f;
  {
   float targetYaw=cameraManualYaw+steeringInput*.12f;
   cameraYaw+=(targetYaw-cameraYaw)*.14f;
  }
  if(hornWindow>0)hornWindow--;
  if(brakeActive){
   /* Progressive road-car braking: decelerates firmly without snapping to zero. */
   speedKmh-=0.42f+(speedKmh*.0045f);
   if(speedKmh<0)speedKmh=0;
  }else{
   speedKmh+=(throttle*(2.05f+vehicle_acceleration(currentVehicle,engineStage[currentVehicle])*1.45f))-.045f;
   if(speedKmh<0)speedKmh=0;
  }
  if(speedKmh>vehicle_top_speed(currentVehicle,engineStage[currentVehicle]))speedKmh=vehicle_top_speed(currentVehicle,engineStage[currentVehicle]);
  creditProgress+=speedKmh*.000006f;
  if(creditProgress>=1.0f){upgradeCredits+=100;creditProgress-=1.0f;if(upgradeCredits>6000)upgradeCredits=6000;}
  roadScroll+=speedKmh*.00145f;if(roadScroll>514.5f)roadScroll-=514.5f;
  for(int i=0;i<MAX_NPC;i++){
   /* Relative motion: same-direction cars can pull away or be overtaken.
      Oncoming cars approach faster; NPCs are never frozen with player braking. */
   float npcSignedSpeed=(float)traffic[i].direction*traffic[i].v;
   traffic[i].z+=(npcSignedSpeed-speedKmh)*.00145f;
   /* Keep traffic in a much longer visible loop. Cars are recycled
      farther away, not immediately after passing the player. */
   if(traffic[i].z < -TRAFFIC_REAR_LIMIT){
    /* A passed car remains in the traffic simulation for 300 m behind
       the camera before being recycled to the far road ahead. */
    traffic[i].z=TRAFFIC_FRONT_LIMIT-18.0f-(float)(i*7);
    traffic[i].x=(float)((i%5)-2)*1.25f;
   }else if(traffic[i].z > TRAFFIC_FRONT_LIMIT){
    /* Cars in front remain allocated/visible until the 500 m boundary. */
    traffic[i].z=-TRAFFIC_REAR_LIMIT+18.0f+(float)(i*7);
    traffic[i].x=(float)((i%5)-2)*1.25f;
   }
   if(traffic[i].style&&(i%2)==0)
    traffic[i].x+=(float)sin((double)(roadScroll+i))*.002f;
  }
  gsKit_clear(gs,nightMode?col(7,12,22):col(90,145,175));
  drawRoad();
  /* This renderer has no depth buffer. Draw distant traffic first so nearer
     vehicles are not accidentally painted over by cars farther down-road. */
  {
   int order[MAX_NPC];
   for(int i=0;i<MAX_NPC;i++)order[i]=i;
   for(int i=0;i<MAX_NPC-1;i++)for(int j=i+1;j<MAX_NPC;j++)
    if(traffic[order[i]].z<traffic[order[j]].z){
     int tmp=order[i];order[i]=order[j];order[j]=tmp;
    }
   for(int k=0;k<MAX_NPC;k++){
    int i=order[k];
    /* No rear-view camera exists in this build, so negative-z cars are
       retained by simulation but naturally outside the forward projection. */
    if(traffic[i].z < 0.85f || traffic[i].z > TRAFFIC_FRONT_LIMIT)continue;
    drawCar(traffic[i].x,traffic[i].z,VEHICLES[traffic[i].model].length*.72f,
      VEHICLES[traffic[i].model].width*.82f,trafficColor(traffic[i].color),
      traffic[i].model,0,traffic[i].style);
   }
  }
  drawCar(playerX,4.25f,VEHICLES[currentVehicle].length,VEHICLES[currentVehicle].width,col(PAINTS[paintIndex][0],PAINTS[paintIndex][1],PAINTS[paintIndex][2]),currentVehicle,1,engineStage[currentVehicle]>0);
  drawHud();
  gsKit_queue_exec(gs);gsKit_sync_flip(gs);gsKit_queue_reset(gs->Per_Queue);
 }
 return 0;
}
