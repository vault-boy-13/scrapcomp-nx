/* 5 x 7 uppercase pixel font. Each byte describes one scanline. */
typedef struct {unsigned code; unsigned char rows[7];} Letter;
static const Letter letters[]={
{'L',{16,16,16,16,16,16,31}},
{'R',{30,17,17,30,20,18,17}},{'W',{17,17,17,21,21,21,10}},
{'I',{14,4,4,4,4,4,14}},{'N',{17,25,25,21,19,19,17}},
{'D',{30,17,17,17,17,17,30}},{'%',{17,2,2,4,8,8,17}},
{'0',{14,17,19,21,25,17,14}},{'1',{4,12,4,4,4,4,14}},{'2',{14,17,1,2,4,8,31}},
{'3',{30,1,1,14,1,1,30}},{'4',{2,6,10,18,31,2,2}},{'5',{31,16,16,30,1,1,30}},
{'6',{6,8,16,30,17,17,14}},{'7',{31,1,2,4,8,8,8}},{'8',{14,17,17,14,17,17,14}},{'9',{14,17,17,15,1,2,12}},
{'.',{0,0,0,0,0,12,12}},{'/',{1,1,2,4,8,16,16}},{'-',{0,0,0,31,0,0,0}},
{'A',{14,17,17,31,17,17,17}},{'B',{30,17,17,30,17,17,30}},{'C',{15,16,16,16,16,16,15}},
{'E',{31,16,16,30,16,16,31}},{'F',{31,16,16,30,16,16,16}},{'G',{15,16,16,23,17,17,15}},
{'H',{17,17,17,31,17,17,17}},{'K',{17,18,20,24,20,18,17}},{'M',{17,27,21,21,17,17,17}},
{'O',{14,17,17,17,17,17,14}},{'P',{30,17,17,30,16,16,16}},{'S',{15,16,16,14,1,1,30}},
{'T',{31,4,4,4,4,4,4}},{'U',{17,17,17,17,17,17,14}},{'X',{17,17,10,4,10,17,17}},
{'Y',{17,17,10,4,4,4,4}},{0x401,{10,0,31,16,30,16,31}},
{0x411,{31,16,16,30,17,17,30}},{0x413,{31,16,16,16,16,16,16}},{0x414,{6,10,10,10,10,31,17}},
{0x416,{21,21,21,14,21,21,21}},{0x417,{30,1,1,14,1,1,30}},{0x418,{17,17,19,21,25,17,17}},
{0x419,{10,4,17,19,21,25,17}},{0x41b,{7,9,9,9,9,9,17}},{0x41f,{31,17,17,17,17,17,17}},
{0x423,{17,17,17,15,1,1,14}},{0x424,{4,14,21,21,21,14,4}},{0x426,{18,18,18,18,18,31,1}},
{0x427,{17,17,17,15,1,1,1}},{0x428,{21,21,21,21,21,21,31}},{0x429,{21,21,21,21,21,31,1}},
{0x42a,{24,8,8,14,9,9,14}},{0x42b,{17,17,17,29,21,21,29}},{0x42c,{16,16,16,30,17,17,30}},
{0x42d,{14,17,1,7,1,17,14}},{0x42e,{18,21,21,29,21,21,18}},{0x42f,{15,17,17,15,5,9,17}}};
static uint32_t *pixels;
static int stride,lines;
static void box(int x,int y,int w,int h,uint32_t c){
 if(x<0||y<0||x+w>stride||y+h>lines)return;
 for(int j=y;j<y+h;j++)for(int i=x;i<x+w;i++)pixels[j*stride+i]=c;
}
static void label(int x,int y,int z,unsigned c,const char *s){
 static const char latin[]="A B  E    K MHO PCT  X          ";
 while(*s){
  unsigned u=(unsigned char)*s++;
  if(u>=192&&*s)u=((u&31)<<6)|(*s++&63);
  if(u>=0x410&&u<=0x42f&&latin[u-0x410]!=' ')u=latin[u-0x410];
  if(u!=' ')for(unsigned k=0;k<sizeof letters/sizeof letters[0];k++)if(letters[k].code==u){
   for(int j=0;j<7;j++)for(int i=0;i<5;i++)if(letters[k].rows[j]&(16>>i))box(x+i*z,y+j*z,z,z,c);
   break;
  }
  x+=6*z;
 }
}
int panel_draw(unsigned *w,unsigned *h){
 int full=open&&!hide;
 *w=full?PANEL_W:396;*h=full?PANEL_H:36;
 return full||v[METER]||open||scrap_diag_active();
}
void panel_pixels(uint32_t *buf,unsigned w,unsigned h){
 pixels=buf;stride=w;lines=h;
 const unsigned bg=0xff1e1510,base=0xff30241b,white=0xfff9f4ed,muted=0xffc7b39e,
  cyan=0xffddec53,gold=0xff58c1ff;
 box(0,0,w,h,bg);box(0,0,5,h,cyan);
 char str[96];snprintf(str,sizeof str,"%u.%u FPS",tenths/10,tenths%10);
 unsigned seconds; ScrapDiagState status=scrap_diag_status(&seconds);
 if(w<PANEL_W){
  if(status==SCRAP_DIAG_ACTIVE){
   snprintf(str,sizeof str,"REC SD  %u СЕК  /  %u.%u FPS",seconds,tenths/10,tenths%10);
   label(18,11,2,gold,str);
  }else{
   snprintf(str,sizeof str,"%u.%u FPS  %u.%u MS  %u DRAW",tenths/10,tenths%10,ms10/10,ms10%10,draws);
   label(18,11,2,cyan,str);
  }
  return;
 }
 label(27,24,3,white,((const char*[]){"ОБЩИЕ","КОСМОС","ПРОЁМЫ","ИНТЕРЬЕР"})[profile]);label(250,28,2,cyan,str);
 unsigned rw,rh,tw,th;panel_size(&rw,&rh,&tw,&th);
 snprintf(str,sizeof str,"%u X %u",tw,th);label(422,28,2,gold,str);
 box(24,62,544,2,base);
 int line=0;
 for(int i=0;i<MENU_ROWS;i++){
  if(!visible_setting(i))continue;
  int y=67+29*line++;unsigned c=row==i?cyan:white;
  if(row==i){box(15,y,562,28,base);box(15,y,4,28,cyan);}
  if(i==RECORD){
   label(28,y+10,2,c,"ЗАПИСЬ НА SD");
   if(status==SCRAP_DIAG_ACTIVE)snprintf(str,sizeof str,"REC %u СЕК",seconds);
   else snprintf(str,sizeof str,"%s",status==SCRAP_DIAG_STOPPING?"СОХРАНЕНИЕ":
     status==SCRAP_DIAG_SAVED?"СОХРАНЕНО":status==SCRAP_DIAG_ERROR?"ОШИБКА SD":"ВЫКЛ");
   label(421,y+10,2,status==SCRAP_DIAG_ACTIVE?gold:c,str);
   continue;
  }
  label(28,y+10,2,c,i==BAY&&profile==2?"УПРОЩЕНИЕ ФОНА":names[i]);
  int fill=((i==SHADOW?shadow_rank[v[i]]:v[i])-low[i])*140/(high[i]-low[i]);
  box(255,y+18,140,4,0xff594536);box(255,y+18,fill,4,c);box(252+fill,y+10,6,14,c);
  if(i==RES)snprintf(str,sizeof str,"%u X %u",rw,rh);
  else if(i==AA)snprintf(str,sizeof str,"%s",((const char*[]){"ВЫКЛ","1.25X","1.50X","2.00X"})[v[i]]);
  else if(i==CAP)snprintf(str,sizeof str,"%s",((const char*[]){"БЕЗ ЛИМИТА","30","45","60"})[v[i]]);
  else if(i==FOG)snprintf(str,sizeof str,"%s",((const char*[]){"ВЫКЛ","СЛАБО","СРЕДНЕ","ГУСТО","ПОДБОР ЦВЕТА"})[v[i]]);
  else if(i==CPU)snprintf(str,sizeof str,"%s",v[i]?"АВТО 1326":"ПРОФИЛЬ");
  else if(i==BAY&&profile==2)snprintf(str,sizeof str,"%s",((const char*[]){"ВЫКЛ","СЛАБО","СРЕДНЕ","СИЛЬНО"})[v[i]]);
  else if(i==BAY)snprintf(str,sizeof str,"%s",((const char*[]){"МИНИМУМ","НИЗКО","СРЕДНЕ","ВЫСОКО"})[v[i]]);
  else if(i==HUD||i==LOCALITY)snprintf(str,sizeof str,"%u%%",v[i]);
  else if(i==SHADOW)snprintf(str,sizeof str,"%s",((const char*[]){"ВЫКЛ","НИЗКИЕ","СРЕДНИЕ","ОРИГИНАЛ"})[shadow_rank[v[i]]]);
  else if(i==METER||i==SKY||i>=GLOW)snprintf(str,sizeof str,"%s",v[i]?"ВКЛ":"ВЫКЛ");
  else snprintf(str,sizeof str,"%u 000",v[i]);
  label(421,y+10,2,c,str);
 }
 snprintf(str,sizeof str,"GPU %uX%u / ЗОНА %u / ОТСЕЧЕНО %u",actual_w,actual_h,zone_id,drops);
 label(26,478,2,cyan,str);
 if(row==RECORD)label(26,501,2,muted,"ЛОГИ / ПРОФИЛЬ / ДО 120 СЕК");
 else label(26,501,2,failed?gold:muted,failed?"ОШИБКА ЗАПИСИ НА SD":row==BAY&&profile==2?"ДЕТАЛИ ЗА ПРОЁМАМИ":tips[row]);
 box(24,532,544,2,base);
 label(26,548,2,dirty?gold:cyan,row==RECORD?(status==SCRAP_DIAG_ACTIVE?"A ОСТАНОВИТЬ":"A НАЧАТЬ"):"A СОХРАНИТЬ");label(313,548,2,white,"B ОТМЕНИТЬ");
 label(26,578,2,muted,row==RECORD?"X СОХРАНИТЬ ОТЧЁТ":"X СБРОС");label(313,578,2,muted,"Y УДЕРЖАТЬ ДЛЯ ВИДА");
}
