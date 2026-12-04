#define SYS_read 63
#define SYS_write 64
#define SYS_openat 56
#define SYS_exit 93
#define SYS_mmap 222
#define AT_FDCWD -100
#define O_RDWR 2
#define PROT_RW 3
#define MAP_SHARED 1

static long s3(long n,long a,long b,long c){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2):"memory");return x0;}
static long s4(long n,long a,long b,long c,long d){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c,x3 asm("x3")=d;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3):"memory");return x0;}
static long s6(long n,long a,long b,long c,long d,long e,long f){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c,x3 asm("x3")=d,x4 asm("x4")=e,x5 asm("x5")=f;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3),"r"(x4),"r"(x5):"memory");return x0;}
static void ps(const char*s){unsigned long n=0;while(s[n])n++;s3(SYS_write,1,(long)s,n);}
static void ph(unsigned v){const char*h="0123456789abcdef";char b[11];b[0]='0';b[1]='x';for(int i=0;i<8;i++)b[2+i]=h[(v>>((7-i)*4))&15];b[10]=0;ps(b);}
static void pr(const char*name,unsigned v){ps(name);ps("=");ph(v);ps("\n");}
static unsigned rd32(unsigned char*base,unsigned off){return *(volatile unsigned int*)(base+off);}

void _start(void){
	long fd=s4(SYS_openat,AT_FDCWD,(long)"/dev/mem",O_RDWR,0);
	if(fd<0){ps("regdump: no /dev/mem\n");s3(SYS_exit,0,0,0);}
	unsigned char*phy=(unsigned char*)s6(SYS_mmap,0,0x1000,PROT_RW,MAP_SHARED,fd,0x135d0000);
	unsigned char*dwc=(unsigned char*)s6(SYS_mmap,0,0x1000,PROT_RW,MAP_SHARED,fd,0x13600000);
	if((long)phy<0||(long)dwc<0){ps("regdump: mmap failed\n");s3(SYS_exit,0,0,0);}
	ps("regdump PHY ");
	pr("LINKCTRL",rd32(phy,0x04));
	pr("CLKRST",  rd32(phy,0x20));
	pr("UTMI",    rd32(phy,0x50));
	pr("HSP",     rd32(phy,0x54));
	pr("HSPPARA", rd32(phy,0x58));
	pr("HSPTEST", rd32(phy,0x5c));
	ps("regdump DWC3 ");
	pr("GCTL",   rd32(dwc,0x10));
	pr("GSTS",   rd32(dwc,0x14));
	pr("GSNPSID",rd32(dwc,0x18));
	pr("DCFG",   rd32(dwc,0xc00));
	pr("DCTL",   rd32(dwc,0xc04));
	pr("DSTS",   rd32(dwc,0xc0c));
	s3(SYS_exit,0,0,0);
}
