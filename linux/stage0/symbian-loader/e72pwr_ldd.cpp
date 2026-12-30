// SPDX-License-Identifier: MIT
// e72pwr.ldd (E72, Symbian 9.3): how Symbian idles. power.dll (fw 091.003) traces every idle with
// OST (BTrace category 0xa2, uid 0x2001c181: the chosen mode, the mode left, the time asleep, the
// line that woke it) and keeps a per-mode time account only while that trace is on (0x80117ef8).
// A BTrace handler of ours takes those records into a ring with the fast counter; everything else
// goes on to the handler that was there. ReadVirt / RegProbe read kernel memory and the c6
// peripheral window (no side effects). Headers: driver/stage-e5.
#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include "runblob.h"

const TUint32 KPowerUid=0x2001c181u;
const TUint KCatOst=0xa2;
const TInt KRingRecs=8192;

static TUint32* gRing;			// KRingRecs records of KPwrRecWords words
static volatile TUint32 gHead, gTail, gDropped;
static BTrace::THandler gPrev;
static TInt gPrevFilter=-1;

static TBool PwrHandler(TUint32 aHeader, TUint32 aHeader2, const TUint32 aContext, const TUint32 a1,
			const TUint32 a2, const TUint32 a3, const TUint32 aExtra, const TUint32 aPc){
	if(((aHeader>>16)&0xff)==KCatOst && (a1==KPowerUid || aHeader2==KPowerUid)){
		TInt irq=NKern::DisableAllInterrupts();
		TUint32* ring=gRing;
		if(ring){
			if(gHead-gTail<(TUint32)KRingRecs){
				TUint32* r=ring+(gHead%KRingRecs)*KPwrRecWords;
				r[0]=NKern::FastCounter(); r[1]=aHeader; r[2]=aHeader2; r[3]=aContext;
				r[4]=a1; r[5]=a2; r[6]=a3;
				gHead++;
			} else {
				gDropped++;
			}
		}
		NKern::RestoreInterrupts(irq);
		return ETrue;	// also "on" for power.dll's filter checks: its idle account runs
	}
	return gPrev ? gPrev(aHeader, aHeader2, aContext, a1, a2, a3, aExtra, aPc) : EFalse;
}

// device pages Symbian 091.003 maps in the c6 window (kernel L1 in the RAM dump): the DSP memory
// 0x30000000.. at c6018000, 0x20020000..0x2004ffff at c6020000, the INTC 0x20400000 at c6060000
static TBool Mapped(TUint32 aVa){
	if(aVa&3){return EFalse;}
	return (aVa>=0xc6018000u && aVa<0xc601c000u) || (aVa>=0xc6020000u && aVa<0xc6050000u) ||
		(aVa>=0xc6060000u && aVa<0xc6061000u);
}

class DPwrChan : public DLogicalChannelBase{
	public:
		virtual ~DPwrChan(){Stop();}
		virtual TInt DoCreate(TInt, const TDesC8*, const TVersion&){return KErrNone;}
		virtual TInt Request(TInt aFunction, TAny* a1, TAny* a2);
	private:
		TInt Start();
		TInt Stop();
		TInt Read(TAny* aDes);
};

TInt DPwrChan::Start(){
	if(gRing){return KErrInUse;}
	TUint32* ring=(TUint32*)Kern::Alloc(KRingRecs*KPwrRecWords*4);
	if(!ring){return KErrNoMemory;}
	gHead=gTail=gDropped=0;
	gRing=ring;
	gPrev=BTrace::SetHandler(PwrHandler);
	gPrevFilter=BTrace::SetFilter(KCatOst, 1);
	return gPrevFilter;
}

TInt DPwrChan::Stop(){
	if(!gRing){return KErrNone;}
	BTrace::SetFilter(KCatOst, gPrevFilter>0 ? 1 : 0);
	BTrace::SetHandler(gPrev);
	TInt irq=NKern::DisableAllInterrupts();
	TUint32* ring=gRing;
	gRing=NULL;
	NKern::RestoreInterrupts(irq);
	Kern::Free(ring);
	return (TInt)gDropped;
}

// copies the records not read yet (as many as fit), returns how many
TInt DPwrChan::Read(TAny* aDes){
	if(!gRing){return KErrNotReady;}
	TInt max=Kern::ThreadGetDesMaxLength(&Kern::CurrentThread(), aDes);
	if(max<KPwrRecWords*4){return KErrArgument;}
	TUint32 stage[32*KPwrRecWords];
	TInt done=0;
	for(;;){
		TInt n=0;
		TInt irq=NKern::DisableAllInterrupts();
		while(n<32 && gTail!=gHead && (done+n+1)*KPwrRecWords*4<=max){
			TUint32* r=gRing+(gTail%KRingRecs)*KPwrRecWords;
			for(TInt i=0; i<KPwrRecWords; ++i){stage[n*KPwrRecWords+i]=r[i];}
			gTail++;
			n++;
		}
		NKern::RestoreInterrupts(irq);
		if(!n){break;}
		TPtrC8 p((const TUint8*)stage, n*KPwrRecWords*4);
		TInt r=Kern::ThreadDesWrite(&Kern::CurrentThread(), aDes, p, done*KPwrRecWords*4);
		if(r!=KErrNone){return r;}
		done+=n;
	}
	return done;
}

TInt DPwrChan::Request(TInt aFunction, TAny* a1, TAny* a2){
	if(aFunction==RRunBlob::EControlPwrStart){return Start();}
	if(aFunction==RRunBlob::EControlPwrStop){return Stop();}
	if(aFunction==RRunBlob::EControlPwrRead){return Read(a1);}

	// kernel ram (not the c6 window), page by page through Kern::SafeRead
	if(aFunction==RRunBlob::EControlReadVirt){
		TUint32 va=(TUint32)a1;
		TInt maxlen=Kern::ThreadGetDesMaxLength(&Kern::CurrentThread(), a2);
		if(maxlen<=0 || maxlen>0x1000){return KErrArgument;}
		if(va<0xc7000000u && va+(TUint32)maxlen>0xc6000000u){return KErrAccessDenied;}
		TUint8 stage[0x100];
		TInt done=0, bad=0;
		while(done<maxlen){
			TInt n=maxlen-done; if(n>(TInt)sizeof(stage)){n=sizeof(stage);}
			if(Kern::SafeRead((const TAny*)(va+done), stage, n)!=0){
				for(TInt i=0; i<n; ++i){stage[i]=0xee;}
				bad++;
			}
			TPtrC8 p(stage, n);
			TInt r=Kern::ThreadDesWrite(&Kern::CurrentThread(), a2, p, done);
			if(r!=KErrNone){return r;}
			done+=n;
		}
		return bad;
	}

	// RegProbeGated (runblob.h): the gate check and the read with interrupts off, so no driver switches
	// the module's clock off in between
	if(aFunction==RRunBlob::EControlRegProbeGated){
		static TUint32 in[KRegProbeMax*KGatedWords];
		static TUint32 o[KRegProbeMax];
		TPtr8 ip((TUint8*)in, 0, sizeof(in));
		TInt rr=Kern::ThreadDesRead(&Kern::CurrentThread(), a1, ip, 0);
		if(rr!=KErrNone){return rr;}
		TInt n=ip.Length()/(4*KGatedWords);
		TInt irq=NKern::DisableAllInterrupts();
		for(TInt i=0; i<n; ++i){
			const TUint32* e=in+KGatedWords*i;
			TBool ok=Mapped(e[0]);
			for(TInt g=0; g<2 && ok; ++g){
				TUint32 gva=e[1+2*g], m=e[2+2*g];
				if(m){ok=Mapped(gva) && (*(volatile TUint32*)gva & m)==m;}
			}
			o[i]=ok ? *(volatile TUint32*)e[0] : 0xdeadc6c6u;
		}
		NKern::RestoreInterrupts(irq);
		TPtrC8 src((const TUint8*)o, n*4);
		return Kern::ThreadDesWrite(&Kern::CurrentThread(), a2, src, 0);
	}

	// a list of registers in the c6 window, one word each (registers without read side effects only)
	if(aFunction==RRunBlob::EControlRegProbe){
		TUint32 in[KRegProbeMax];
		TPtr8 ip((TUint8*)in, 0, sizeof(in));
		TInt rr=Kern::ThreadDesRead(&Kern::CurrentThread(), a1, ip, 0);
		if(rr!=KErrNone){return rr;}
		TInt n=ip.Length()/4;
		TUint32 o[KRegProbeMax];
		for(TInt i=0; i<n; ++i){
			TUint32 v=in[i];
			o[i]=(v>=0xc6000000u && v<0xc7000000u && !(v&3)) ? *(volatile TUint32*)v : 0xdeadc6c6u;
		}
		TPtrC8 src((const TUint8*)o, n*4);
		return Kern::ThreadDesWrite(&Kern::CurrentThread(), a2, src, 0);
	}
	return KErrNotSupported;
}

class DPwrFactory : public DLogicalDevice{
	public:
		DPwrFactory(){iVersion=TVersion(1, 0, 0); iParseMask=0;}
		virtual TInt Install(){return SetName(&KRunBlobName);}
		virtual void GetCaps(TDes8& aDes) const{
			TVersion v=iVersion;
			Kern::InfoCopy(aDes, (const TUint8*)&v, sizeof(v));
		}
		virtual TInt Create(DLogicalChannelBase*& aChannel){
			aChannel=new DPwrChan;
			return aChannel ? KErrNone : KErrNoMemory;
		}
};

DECLARE_STANDARD_LDD(){
	return new DPwrFactory;
}
