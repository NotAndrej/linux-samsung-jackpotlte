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
static long wr(long fd,unsigned char r,unsigned char v){unsigned char b[2];b[0]=r;b[1]=v;return s3(SYS_write,fd,(long)b,2);}
static unsigned char rd(long fd,unsigned char r){unsigned char v=0;if(s3(SYS_write,fd,(long)&r,1)!=1)return 0;if(s3(SYS_read,fd,(long)&v,1)!=1)return 0;return v;}
static void slp(long ms){long ts[2];ts[0]=ms/1000;ts[1]=(ms%1000)*1000000L;s3(SYS_nanosleep,(long)ts,0,0);}
static long openaddr(unsigned char addr){
	for(int n=0;n<12;n++){
		char p[16];const char*d="/dev/i2c-";int i=0;while(d[i]){p[i]=d[i];i++;}
		if(n>=10)p[i++]='0'+n/10; p[i++]='0'+n%10; p[i]=0;
		long f=s4(SYS_openat,AT_FDCWD,(long)p,O_RDWR,0);
		if(f<0)continue;
		s3(SYS_ioctl,f,I2C_SLAVE,addr);
		if(wr(f,0xf8,0x00)==2) return f;   /* write probe; 2 bytes accepted => ACK */
		s3(SYS_close,f,0,0);
	}
	return -1;
}
static void dump(long fd){
	ps("  01=");ph(rd(fd,0x01));ps("02=");ph(rd(fd,0x02));
	ps("18=");ph(rd(fd,0x18));ps("19=");ph(rd(fd,0x19));
	ps("1E=");ph(rd(fd,0x1e));ps("1F=");ph(rd(fd,0x1f));
	ps("27=");ph(rd(fd,0x27));ps("28=");ph(rd(fd,0x28));ps("\n");
	unsigned char m=rd(fd,0xb3);
	ps("  B2(ADC)=");ph(rd(fd,0xb2));ps("B3(MON1)=");ph(m);
	ps("B4(MON2)=");ph(rd(fd,0xb4));ps("E0=");ph(rd(fd,0xe0));
	ps("cc1=");ph(m&7);ps("cc2=");ph((m>>3)&7);ps("\n");
}
void _start(void){
	ps("pdpoke: begin\n");
	long fd=openaddr(0x3C);
	if(fd<0){ps("pdpoke: no PD chip (0x3C)\n");s3(SYS_exit,0,0,0);}
	ps("pdpoke: == PD before ==\n"); dump(fd);

	/* vendor reg_init */
	wr(fd,0x02,(unsigned char)((rd(fd,0x02)&0x0f)|0xf0));  /* CC OCP 575mV */
	wr(fd,0x1e,9);                                          /* SET_RD 428mV */
	wr(fd,0x1f,52);                                         /* SET_RP 2057mV */
	wr(fd,0x27,0x00);
	wr(fd,0x28,0x00);

	/* normal mode: DRP + Rp180, exit LPM */
	unsigned char d=rd(fd,0x18); d=(unsigned char)((d & ~0x33)|0x03|0x20); wr(fd,0x18,d);
	d=rd(fd,0x01); wr(fd,0x01,(unsigned char)(d & ~0x02));
	slp(1500);
	ps("pdpoke: == after DRP normal mode ==\n"); dump(fd);

	/* phase B: force UFP sink, manual Rd on both CC lines */
	wr(fd,0x18,0x02);          /* UFP */
	wr(fd,0x27,0x80);          /* Rd sink mode, manual */
	wr(fd,0x28,0x70);          /* CC manual on CC1+CC2 */
	slp(1200);
	ps("pdpoke: == after UFP + manual Rd ==\n"); dump(fd);

	ps("pdpoke: done\n");
	s3(SYS_exit,0,0,0);
}
