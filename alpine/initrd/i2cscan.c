/*
 * i2cscan - probe every /dev/i2c-N for ACKing slaves (i2cdetect read method).
 */
#define SYS_ioctl 29
#define SYS_read 63
#define SYS_write 64
#define SYS_openat 56
#define SYS_close 57
#define SYS_exit 93
#define AT_FDCWD -100
#define I2C_SLAVE 0x0703
#define O_RDWR 2

static long s3(long n,long a,long b,long c){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2):"memory");return x0;}
static long s4(long n,long a,long b,long c,long d){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c,x3 asm("x3")=d;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3):"memory");return x0;}
static void ps(const char*s){unsigned long n=0;while(s[n])n++;s3(SYS_write,1,(long)s,n);}
static void ph(unsigned v){const char*h="0123456789abcdef";char b[5];b[0]='0';b[1]='x';b[2]=h[(v>>4)&15];b[3]=h[v&15];b[4]=0;ps(b);}

void _start(void)
{
	for (int bus=0; bus<12; bus++) {
		char p[16];
		const char*d="/dev/i2c-";int i=0;
		while(d[i]){p[i]=d[i];i++;}
		if(bus>=10)p[i++]='0'+bus/10;p[i++]='0'+bus%10;p[i]=0;
		long fd=s4(SYS_openat,AT_FDCWD,(long)p,O_RDWR,0);
		if(fd<0)continue;
		ps("bus ");ps(p+9);ps(":");
		for(int a=0x03;a<0x78;a++){
			s3(SYS_ioctl,fd,I2C_SLAVE,a);
			unsigned char b=0;
			if(s3(SYS_read,fd,(long)&b,1)==1){ps(" ");ph(a);}
		}
		ps("\n");
		s3(SYS_close,fd,0,0);
	}
	s3(SYS_exit,0,0,0);
}
