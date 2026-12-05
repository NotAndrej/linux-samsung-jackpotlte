/*
 * touchtst: dump touchscreen events to /dev/kmsg.
 * Waits for the ST FTS input device to appear, then prints one line per SYN.
 * Built freestanding (raw syscalls) so it can live in the initramfs.
 */
#define SYS_read 63
#define SYS_write 64
#define SYS_openat 56
#define SYS_close 57
#define SYS_nanosleep 101
#define SYS_exit 93
#define AT_FDCWD -100
#define O_RDONLY 0
#define O_WRONLY 1

static long s3(long n,long a,long b,long c){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2):"memory");return x0;}
static long s4(long n,long a,long b,long c,long d){register long x8 asm("x8")=n,x0 asm("x0")=a,x1 asm("x1")=b,x2 asm("x2")=c,x3 asm("x3")=d;asm volatile("svc #0":"+r"(x0):"r"(x8),"r"(x1),"r"(x2),"r"(x3):"memory");return x0;}
static void slp(long ms){long ts[2];ts[0]=ms/1000;ts[1]=(ms%1000)*1000000L;s3(SYS_nanosleep,(long)ts,0,0);}
static long slen(const char*s){long n=0;while(s[n])n++;return n;}

struct ev { unsigned long sec, usec; unsigned short type, code; int value; };

static int kmsg=-1;
static void kl(const char*s,long x,long y,long p)
{
	char b[64]; int i=0;
	const char*h="touchtst: ";
	while(h[i]){b[i]=h[i];i++;}
	/* "x=NNN y=NNN p=NN" with simple signed decimal */
	const char*lbl[3]={"x="," y="," p="};
	long v[3]={x,y,p};
	for(int k=0;k<3;k++){
		for(int j=0;lbl[k][j];j++)b[i++]=lbl[k][j];
		if(v[k]<0){b[i++]='-';v[k]=-v[k];}
		char d[12];int n=0;if(v[k]==0)d[n++]='0';
		while(v[k]){d[n++]='0'+(v[k]%10);v[k]/=10;}
		while(n)b[i++]=d[--n];
	}
	b[i++]='\n';
	if(kmsg>=0)s3(SYS_write,kmsg,(long)b,i);
}

static int has(const char*s, const char*sub)
{
	for(int i=0;s[i];i++){
		int j=0; while(sub[j] && s[i+j]==sub[j]) j++;
		if(!sub[j]) return 1;
	}
	return 0;
}

static int match_fts(const char*s)
{
	return has(s,"fts") || has(s,"s6sy") || has(s,"sec_ts") || has(s,"touch");
}

static int find_event(char*out)
{
	const char*pre="/sys/class/input/event";
	const char*suf="/device/name";
	for(int i=0;i<32;i++){
		char p[64];int j=0;
		while(pre[j]){p[j]=pre[j];j++;}
		if(i>=10)p[j++]='0'+i/10;p[j++]='0'+i%10;
		for(int k=0;suf[k];k++)p[j++]=suf[k];p[j]=0;
		long f=s4(SYS_openat,AT_FDCWD,(long)p,O_RDONLY,0);
		if(f<0)continue;
		char nm[128];long n=s3(SYS_read,f,(long)nm,127);s3(SYS_close,f,0,0);
		if(n<0)n=0;nm[n]=0;
		if(!match_fts(nm))continue;
		const char*d="/dev/input/event";int q=0;
		while(d[q]){out[q]=d[q];q++;}
		if(i>=10)out[q++]='0'+i/10;out[q++]='0'+i%10;out[q]=0;
		return 1;
	}
	return 0;
}

void _start(void)
{
	kmsg=s4(SYS_openat,AT_FDCWD,(long)"/dev/kmsg",O_WRONLY,0);

	char ev[32];ev[0]=0;
	for(int i=0;i<40&&!ev[0];i++){find_event(ev);if(!ev[0])slp(500);}
	if(!ev[0]){kl("no fts input device",-1,-1,-1);s3(SYS_exit,1,0,0);}

	long fd=s4(SYS_openat,AT_FDCWD,(long)ev,O_RDONLY,0);
	if(fd<0){kl("open failed",-1,-1,-1);s3(SYS_exit,1,0,0);}
	{
		long n=0;char m[32];const char*a="reading ";while(a[n]){m[n]=a[n];n++;}
		for(int k=0;ev[k];k++)m[n++]=ev[k];m[n++]=0;m[n-1]='\n';m[n]=0;
		if(kmsg>=0)s3(SYS_write,kmsg,(long)m,n);
	}

	int x=-1,y=-1,pr=-1;
	struct ev e;
	for(;;){
		long n=s3(SYS_read,fd,(long)&e,sizeof(e));
		if(n<=(long)sizeof(e)){slp(2);continue;}
		if(e.type==3){            /* EV_ABS */
			if(e.code==0x35)x=e.value;        /* ABS_MT_POSITION_X */
			else if(e.code==0x36)y=e.value;   /* ABS_MT_POSITION_Y */
			else if(e.code==0x3a)pr=e.value;  /* ABS_MT_PRESSURE */
		}else if(e.type==0&&e.code==0){       /* SYN_REPORT */
			if(x>=0&&y>=0)kl("",x,y,pr);
			x=-1;y=-1;pr=-1;
		}
	}
}
