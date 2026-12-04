#define SYS_ioctl 29
#define SYS_read 63
#define SYS_write 64
#define SYS_openat 56
#define SYS_close 57
#define SYS_exit 93
#define SYS_nanosleep 101
#define AT_FDCWD -100
#define I2C_SLAVE 0x0703
#define O_RDWR 2

static long s3(long n,long a,long b,long c){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2):"memory");return x0;}
static long s4(long n,long a,long b,long c,long d){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c,x3 asm("x3")=d;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3):"memory");return x0;}
static void ps(const char*s){unsigned long n=0;while(s[n])n++;s3(SYS_write,1,(long)s,n);}
static void ph(unsigned v){const char*h="0123456789abcdef";char b[4];b[0]=h[(v>>4)&15];b[1]=h[v&15];b[2]=' ';b[3]=0;ps(b);}
static long wr(long fd,unsigned char reg,unsigned char val){unsigned char b[2];b[0]=reg;b[1]=val;return s3(SYS_write,fd,(long)b,2);}
static unsigned char rd(long fd,unsigned char reg){unsigned char v=0;if(s3(SYS_write,fd,(long)&reg,1)!=1)return 0;if(s3(SYS_read,fd,(long)&v,1)!=1)return 0;return v;}
static void slp(long ms){long ts[2];ts[0]=ms/1000;ts[1]=(ms%1000)*1000000L;s3(SYS_nanosleep,(long)ts,0,0);}
static void dump(long fd){
	ps("  ADC61=");ph(rd(fd,0x61));
	ps("DT1_62=");ph(rd(fd,0x62));
	ps("DT2_63=");ph(rd(fd,0x63));
	ps("DT3_64=");ph(rd(fd,0x64));
	ps("CHG68=");ph(rd(fd,0x68));
	ps("\n  CTRL_C7=");ph(rd(fd,0xc7));
	ps("SW_CA=");ph(rd(fd,0xca));
	ps("CFG6F=");ph(rd(fd,0x6f));
	ps("CFG70=");ph(rd(fd,0x70));
	ps("MRSTB71=");ph(rd(fd,0x71));
	ps("\n  APPLE69=");ph(rd(fd,0x69));
	ps("CC_CC=");ph(rd(fd,0xcc));
	ps("DA_DA=");ph(rd(fd,0xda));
	ps("5F=");ph(rd(fd,0x5f));
	ps("\n");
}
void _start(void){
	ps("muicinit: begin\n");
	long fd=-1; int bus=-1;
	for(int n=0;n<12 && fd<0;n++){
		char p[16];const char*d="/dev/i2c-";int i=0;while(d[i]){p[i]=d[i];i++;}
		if(n>=10)p[i++]='0'+n/10; p[i++]='0'+n%10; p[i]=0;
		long f=s4(SYS_openat,AT_FDCWD,(long)p,O_RDWR,0);
		if(f<0)continue;
		s3(SYS_ioctl,f,I2C_SLAVE,0x3D);
		/* ack probe: write REV_ID addr, expect a write of len2 to succeed */
		if(wr(f,0x82,0x00)==2){fd=f;bus=n;}
		else s3(SYS_close,f,0,0);
	}
	if(fd<0){ps("muicinit: no MUIC\n");s3(SYS_exit,0,0,0);}
	ps("muicinit: MUIC on bus ");ph(bus);ps("REV82=");ph(rd(fd,0x82));ps("\n");

	ps("== MUIC before ==\n"); dump(fd);

	ps("== reg_init (USB-C) ==\n");
	wr(fd,0xcc,(unsigned char)(rd(fd,0xcc)|0x02));
	wr(fd,0x08,(unsigned char)(rd(fd,0x08)|0x20));
	wr(fd,0x09,(unsigned char)(rd(fd,0x09)|0x04));
	wr(fd,0xda,(unsigned char)(rd(fd,0xda)&0xef));
	wr(fd,0xc7,0x13);                 /* CTRL_MASK (switch_open|wait|int_mask) */
	wr(fd,0xd8,0x84); wr(fd,0x2c,0x55); wr(fd,0xc3,0x88);   /* OTP trims */
	wr(fd,0x4b,0x00); wr(fd,0x49,0x00); wr(fd,0x4a,0x00); wr(fd,0x5f,0x01);
	slp(1500);
	ps("== after reg_init (auto-detect?) ==\n"); dump(fd);

	ps("== force manual USB (MANSW_USB=0x26) ==\n");
	wr(fd,0xc7,(unsigned char)(rd(fd,0xc7)|0x04));
	wr(fd,0xca,0x26);
	slp(1000);
	dump(fd);

	ps("muicinit: done\n");
	s3(SYS_exit,0,0,0);
}
