/*
 * i2cget BUS ADDR REG [VAL] - read (or write) one byte of an i2c slave.
 * Freestanding, for poking PMIC/MUIC/charger registers from the device shell.
 */
#define SYS_ioctl 29
#define SYS_read 63
#define SYS_write 64
#define SYS_openat 56
#define SYS_exit 93
#define AT_FDCWD -100
#define I2C_SLAVE 0x0703
#define O_RDWR 2

static long s3(long n,long a,long b,long c){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2):"memory");return x0;}
static long s4(long n,long a,long b,long c,long d){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c,x3 asm("x3")=d;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3):"memory");return x0;}
static void ps(const char*s){unsigned long n=0;while(s[n])n++;s3(SYS_write,1,(long)s,n);}
static long num(const char**p,long base){long v=0;int neg=0;const char*s=*p;if(*s=='-'){neg=1;s++;}if(base==16&&s[0]=='0'&&(s[1]=='x'||s[1]=='X'))s+=2;for(;;){int c=*s;int d;if(c>='0'&&c<='9')d=c-'0';else if(c>='a'&&c<='f')d=c-'a'+10;else if(c>='A'&&c<='F')d=c-'A'+10;else break;v=v*base+d;s++;}*p=s;return neg?-v:v;}
static void ph(unsigned v,char*out){const char*h="0123456789abcdef";out[0]='0';out[1]='x';out[2]=h[(v>>4)&15];out[3]=h[v&15];out[4]='\n';out[5]=0;}

void _start(void)
{
	register long *sp asm("sp");
	long argc = sp[0];
	char **argv = (char **)&sp[1];

	if(argc<4){ps("usage: i2cget BUS ADDR REG [VAL]\n");s3(SYS_exit,1,0,0);}
	const char*p=argv[1];long bus=num(&p,10);
	p=argv[2];long addr=num(&p,16);
	p=argv[3];long reg=num(&p,16);

	char path[16];const char*d="/dev/i2c-";int i=0;
	while(d[i]){path[i]=d[i];i++;}
	if(bus>=10)path[i++]='0'+bus/10;path[i++]='0'+bus%10;path[i]=0;

	long fd=s4(SYS_openat,AT_FDCWD,(long)path,O_RDWR,0);
	if(fd<0){ps("i2cget: open failed\n");s3(SYS_exit,1,0,0);}
	s3(SYS_ioctl,fd,I2C_SLAVE,addr);

	if(argc>=5){
		p=argv[4];long val=num(&p,16);
		unsigned char b[2];b[0]=reg;b[1]=val;
		long w=s3(SYS_write,fd,(long)b,2);
		char o[6];ps("wrote ");ph((unsigned)val,o);ps(o);
		(void)w;
	}else{
		unsigned char r=reg,v=0;
		if(s3(SYS_write,fd,(long)&r,1)!=1){ps("i2cget: write reg failed\n");s3(SYS_exit,1,0,0);}
		if(s3(SYS_read,fd,(long)&v,1)!=1){ps("i2cget: read failed\n");s3(SYS_exit,1,0,0);}
		char o[6];ph(v,o);ps(o);
	}
	s3(SYS_exit,0,0,0);
}
