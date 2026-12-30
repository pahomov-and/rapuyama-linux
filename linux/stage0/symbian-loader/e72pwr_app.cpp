// SPDX-License-Identifier: MIT
// e72pwr.exe (E72, Symbian 9.3): how Symbian idles, for the deep sleep work of the Linux port. For
// KSeconds: power.dll's idle traces through e72pwr.ldd into E:\e72pwr.bin (records of KPwrRecWords
// words: fast counter, header, header2, context, uid, trace id, value), and every second power.dll's
// idle object (last sleep, waking line, per-mode time account) and the clock / wake registers into
// E:\e72pwr.log, and a register reference into E:\e72regs.bin (KRanges below). Start it, lock the
// phone and let it lie; the log ends with DONE.
#include <e32std.h>
#include <f32file.h>
#include "runblob.h"

_LIT(KLog, "E:\\e72pwr.log");
_LIT(KBin, "E:\\e72pwr.bin");
_LIT(KRegsFile, "E:\\e72regs.bin");
const TInt KSeconds=150;
const TUint32 KCgcPa=0x20033000u;
const TUint32 KTable=0xc8008e50u;	// power.dll: object, cgc, tick, wake counter, intc...
const TInt KRecBuf=512;

static RFile gLog;
static void L(const TDesC8& m){ gLog.Write(m); gLog.Flush(); }
// RFs::Close is efsrv ordinal 390, past the 351 exports of the E72 ROM (the loader refuses the exe):
// close through RHandleBase (euser) instead
static void FsClose(RFs& aFs){ static_cast<RHandleBase&>(aFs).Close(); }

// CGC 0x80 0xa0 0xb0 0x140 0x150 0x1a0 0x130 0x120 0x14, the wake counter, the wake block, the 32 kHz counter
static const TUint32 KRegs[]={
	0xc6033080u, 0xc60330a0u, 0xc60330b0u, 0xc6033140u, 0xc6033150u, 0xc60331a0u, 0xc6033130u, 0xc6033120u,
	0xc6033014u, 0xc603362cu, 0xc60333c0u, 0xc6033350u,
};
const TInt KNRegs=sizeof(KRegs)/sizeof(KRegs[0]);

// The register reference for the Linux deep sleep work: every second the ranges below (physical) into
// E:\e72regs.bin through RegProbeGated, a module's registers only while its CGC gates are on (gate =
// CGC offset and mask, mask 0 = none). Left out: words with read side effects (FIFOs, the interrupt
// banks' +0x3c drain, the INTC's +0x08, the i2c IV at +0x0c), blocks that may be powered down (USB,
// ISP, display, DSP memory) and the modem's shared hardware (ReadHazard: a read of the hardware
// semaphores takes one, the modem then spins forever and the watchdog resets the phone in ~5 s).
// File: 'E72R', 1, n, n addresses, then per second 'SMPL', ms, n values (0xdeadc6c6 = gated).
struct TRegRange{ TUint32 iStart, iEnd; TUint16 iG1, iM1, iG2, iM2; TUint32 iSkip1, iSkip2; };
static const TRegRange KRanges[]={
	{ 0x20033000u, 0x20033400u, 0, 0, 0, 0, 0, 0 },				// CGC
	{ 0x20033400u, 0x20033440u, 0, 0, 0, 0, 0x2003343cu, 0 },		// interrupt banks 0..4
	{ 0x20033440u, 0x20033480u, 0, 0, 0, 0, 0x2003347cu, 0 },
	{ 0x20033480u, 0x200334c0u, 0, 0, 0, 0, 0x200334bcu, 0 },
	{ 0x200334c0u, 0x20033500u, 0, 0, 0, 0, 0x200334fcu, 0 },
	{ 0x20033500u, 0x20033540u, 0, 0, 0, 0, 0x2003353cu, 0 },
	{ 0x20033600u, 0x20033700u, 0, 0, 0, 0, 0, 0 },				// wake block, SoC watchdog
	{ 0x20031900u, 0x20031b00u, 0, 0, 0, 0, 0, 0 },				// gpio, pads
	{ 0x20032600u, 0x20032680u, 0, 0, 0, 0, 0, 0 },				// dvfs, ACCPLL lock
	{ 0x20040180u, 0x200401c0u, 0, 0, 0, 0, 0, 0 },				// tick
	{ 0x20040280u, 0x20040284u, 0, 0, 0, 0, 0, 0 },				// modem link status
	{ 0x20040300u, 0x20040304u, 0, 0, 0, 0, 0, 0 },
	{ 0x20040400u, 0x20040404u, 0, 0, 0, 0, 0, 0 },
	{ 0x20038300u, 0x20038320u, 0, 0, 0, 0, 0, 0 },				// SIM, not the FIFOs
	{ 0x20032300u, 0x20032344u, 0xd0, 0x80, 0xb0, 0x20, 0x2003231cu, 0x2003230cu },	// hs i2c port 2 (res 0x12)
	{ 0x20032500u, 0x20032544u, 0xd0, 0x01, 0xb0, 0x40, 0x2003251cu, 0x2003250cu },	// hs i2c port 3 (res 0x13)
	{ 0x20032200u, 0x20032240u, 0xd0, 0x40, 0xb0, 0x10, 0x2003221cu, 0x2003220cu },	// i2c0 (res 0x11)
	{ 0x20032800u, 0x2003286cu, 0xd0, 0x20, 0x180, 0x80, 0x20032820u, 0 },	// MMC (res 0x23)
	{ 0x20020600u, 0x20020670u, 0xd0, 0x100, 0, 0, 0x2002062cu, 0x20020638u },	// SPI (res 0x1c), not the FIFOs
	{ 0x20400004u, 0x20400008u, 0, 0, 0, 0, 0, 0 },				// INTC
	{ 0x2040001cu, 0x20400020u, 0, 0, 0, 0, 0, 0 },
	{ 0x20400084u, 0x20400088u, 0, 0, 0, 0, 0, 0 },
	{ 0x20400090u, 0x20400094u, 0, 0, 0, 0, 0, 0 },
	{ 0x2040009cu, 0x204000a0u, 0, 0, 0, 0, 0, 0 },
};
const TInt KMaxRegs=1024;

// never read, whatever the table says: the hardware semaphores (0x20040204 = semaphore 0, around
// every modem cbus transfer; a read >= 1 takes it, 0xffffffff gives it back), the cbus master to the
// PMIC (busy with the modem's transfers) and the SIM FIFOs (a read pops a byte of the card's answer)
static TBool ReadHazard(TUint32 aPa){
	return (aPa>=0x20040200u && aPa<0x20040280u) || (aPa>=0x20030700u && aPa<0x20030740u) ||
		(aPa>=0x20038320u && aPa<0x20038330u);
}

static TUint32 Va(TUint32 aPa){
	if(aPa>=0x20020000u && aPa<0x20050000u){return aPa+0xa6000000u;}
	if(aPa>=0x20400000u && aPa<0x20401000u){return aPa-0x20400000u+0xc6060000u;}
	return 0;
}

GLDEF_C TInt E32Main(){
	RFs fs;
	if(fs.Connect()!=KErrNone){return KErrGeneral;}
	if(gLog.Replace(fs, KLog, EFileWrite)!=KErrNone){FsClose(fs); return KErrGeneral;}
	RFile bin;
	TInt rb=bin.Replace(fs, KBin, EFileWrite);
	TBuf8<400> b;
	b.Format(_L8("e72pwr: power.dll idle trace for %d s (bin %d)\n"), KSeconds, rb); L(b);

	User::FreeLogicalDevice(KRunBlobName);
	TInt rLoad=User::LoadLogicalDevice(KRunBlobLdd);
	b.Format(_L8("Load=%d\n"), rLoad); L(b);
	RRunBlob dev;
	TInt ro=dev.Open();
	b.Format(_L8("Open=%d\n"), ro); L(b);
	if(ro!=KErrNone){gLog.Close(); bin.Close(); FsClose(fs); return ro;}

	TUint32 t[12];
	TPtr8 tp((TUint8*)t, 0, sizeof(t));
	TInt rt=dev.ReadVirt(KTable, tp);
	b.Format(_L8("table %d: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n"), rt,
		t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11]); L(b);
	TUint32 obj=t[0];
	TUint32 o[0x20];
	TPtr8 op((TUint8*)o, 0, sizeof(o));
	dev.ReadVirt(obj, op);
	b.Format(_L8("obj %08x:"), obj);
	for(TInt i=0; i<0x20; ++i){b.AppendFormat(_L8(" %08x"), o[i]);}
	b.Append('\n'); L(b);

	// the reference list
	TUint32* rpa=(TUint32*)User::Alloc(KMaxRegs*4);
	TUint32* rent=(TUint32*)User::Alloc(KMaxRegs*KGatedWords*4);
	TUint32* rval=(TUint32*)User::Alloc((KMaxRegs+2)*4);
	TInt nr=0;
	if(rpa && rent && rval){
		for(TUint i=0; i<sizeof(KRanges)/sizeof(KRanges[0]); ++i){
			const TRegRange& r=KRanges[i];
			for(TUint32 a=r.iStart; a<r.iEnd && nr<KMaxRegs; a+=4){
				if(a==r.iSkip1 || a==r.iSkip2 || !Va(a) || ReadHazard(a)){continue;}
				rpa[nr]=a;
				TUint32* e=rent+KGatedWords*nr;
				e[0]=Va(a);
				e[1]=r.iM1 ? Va(KCgcPa+r.iG1) : 0; e[2]=r.iM1;
				e[3]=r.iM2 ? Va(KCgcPa+r.iG2) : 0; e[4]=r.iM2;
				nr++;
			}
		}
	}
	RFile regs;
	TInt rrg=nr ? regs.Replace(fs, KRegsFile, EFileWrite) : KErrNoMemory;
	if(rrg==KErrNone){
		TUint32 h[3]={0x52323745u, 1, (TUint32)nr};	// 'E72R'
		regs.Write(TPtrC8((const TUint8*)h, sizeof(h)));
		regs.Write(TPtrC8((const TUint8*)rpa, nr*4));
		regs.Flush();
	}
	b.Format(_L8("reference: %d registers, file %d\n"), nr, rrg); L(b);

	TInt rs=dev.PwrStart();
	b.Format(_L8("PwrStart=%d (the filter's earlier value)\n"), rs); L(b);
	L(_L8("columns: s last_sleep_us wake_line win_start acct_on entry_t | acct[0..7] | cgc80 a0 b0 140 150 1a0 130 120 14 wake2c wk3c0 fc350 | records\n"));

	TUint32* rec=(TUint32*)User::Alloc(KRecBuf*KPwrRecWords*4);
	if(!rec){L(_L8("no memory\n"));}
	TUint32 tick0=User::TickCount();
	TInt total=0;
	TUint32 addrs[KNRegs], vals[KNRegs];
	for(TInt i=0; i<KNRegs; ++i){addrs[i]=KRegs[i];}
	TPtrC8 ap((const TUint8*)addrs, sizeof(addrs));
	for(TInt s=0; s<KSeconds; ++s){
		User::After(1000000);
		TInt got=0;
		if(rec){
			for(;;){
				TPtr8 rp((TUint8*)rec, 0, KRecBuf*KPwrRecWords*4);
				TInt n=dev.PwrRead(rp);
				if(n<=0){break;}
				if(rb==KErrNone){bin.Write(rp.Left(n*KPwrRecWords*4));}
				got+=n;
				if(n<KRecBuf){break;}
			}
		}
		total+=got;
		dev.ReadVirt(obj, op);
		TUint32 acct[8];
		TPtr8 cp((TUint8*)acct, 0, sizeof(acct));
		if(o[0x5c/4]){dev.ReadVirt(o[0x5c/4], cp);}
		else{for(TInt i=0; i<8; ++i){acct[i]=0;}}
		TPtr8 vp((TUint8*)vals, 0, sizeof(vals));
		dev.RegProbe(ap, vp);
		b.Format(_L8("%u %u %x %08x %u %08x |"), (User::TickCount()-tick0)*1000/64, o[0x2c/4], o[0x4c/4],
			o[0x58/4], o[0x60/4], o[0x64/4]);
		for(TInt i=0; i<8; ++i){b.AppendFormat(_L8(" %u"), acct[i]);}
		b.Append(_L8(" |"));
		for(TInt i=0; i<KNRegs; ++i){b.AppendFormat(_L8(" %08x"), vals[i]);}
		b.AppendFormat(_L8(" | %d\n"), got);
		L(b);
		if(rrg==KErrNone){
			rval[0]=0x4c504d53u;	// 'SMPL'
			rval[1]=(User::TickCount()-tick0)*1000/64;
			TInt bad=0;
			for(TInt i=0; i<nr; i+=KRegProbeMax){
				TInt n=nr-i; if(n>KRegProbeMax){n=KRegProbeMax;}
				TPtrC8 ep((const TUint8*)(rent+KGatedWords*i), n*KGatedWords*4);
				TPtr8 vp((TUint8*)(rval+2+i), 0, n*4);
				if(dev.RegProbeGated(ep, vp)!=KErrNone){bad++;}
			}
			regs.Write(TPtrC8((const TUint8*)rval, (nr+2)*4));
			regs.Flush();	// a reset keeps what is on the card
			if(bad){b.Format(_L8("reference: %d failed probes\n"), bad); L(b);}
		}
	}
	TInt dropped=dev.PwrStop();
	if(rb==KErrNone){bin.Close();}
	if(rrg==KErrNone){regs.Close();}
	b.Format(_L8("PwrStop=%d (records dropped), %d records\nDONE\n"), dropped, total); L(b);
	if(rec){User::Free(rec);}
	User::Free(rpa); User::Free(rent); User::Free(rval);
	dev.Close();
	gLog.Close();
	FsClose(fs);
	return KErrNone;
}
