// E5-00 (Symbian 9.3 / EKA2 kernel) booter + ram log reader. the e6bfix path of
// runblob_ldd.cpp cut down to what the 9.3 ekern can do. used by both apps:
//   LDD_SRC=e5boot_ldd.cpp RB_DEFS="-DRB_IMAGE_BOOT -DRB_E5" ... boot_app.cpp  (e5boot)
//   LDD_SRC=e5boot_ldd.cpp RB_DEFS="-DRB_E5" ... ramread_app.cpp               (e5logs)
// controls: AllocBoot, LoadChunk, Boot, ReadPhys. nothing else from runblob.
//
// differences to runblob_ldd.cpp (all checked against the E5 ROM export tables):
// - no TRamDefragRequest (ekern ordinals 880-885 are empty on 9.3). AllocBoot
//   retries the AllocPhysicalRam ladder with sleeps in between, then falls back
//   to ClaimPhysicalRam on a window that is free right now
// - the headers come from driver/stage-e5 (the ^3 DObject virtuals removed)
// - Boot() does NO hardware prep. the E6 PrepareHw writes clock gates, the bt
//   uart and both watchdogs through 0xc6000000+ addresses that are only known
//   from the E6. on the E5 Symbian kicked the soc counter (~13 s) and the pmic
//   (48 s) every 3 s, so >=10 s are left at the handoff, linux's wdt driver has
//   to take over in that time. no ISASW handoff block either (E6 modem sw)
#include <kernel/kernel.h>
#include <kernel/kern_priv.h>
#include <kernel/cache.h>
#include <platform.h> // DPlatChunkHw, Epoc::AllocPhysicalRam, EMapAttr*
#include "runblob.h"
#include "tramp_boot.hdr" // KTrampBoot[], KTrampBootLen (kernel handoff)

typedef void (*TBootFn)(TUint32 aEntry, TUint32 aMach, TUint32 aDtb, TUint32 aWdog);

// ram log: linux mirrors printk here (earlycon=ramcon,<phys>). must stay out of
// the boot chunk and below the superpage at 0x1fd00000. the e5rom probe's free
// map decides the final value, build with -DRB_LOGPHYS=0x........ to change it
#ifndef RB_LOGPHYS
#define RB_LOGPHYS 0x1f000000u
#endif

// cp15 helpers (arm, supervisor), same as runblob_ldd.cpp
static TUint32 Ttbr0(){TUint32 v; asm volatile("mrc p15,0,%0,c2,c0,0":"=r"(v)); return v;}
static TUint32 Ttbcr(){TUint32 v; asm volatile("mrc p15,0,%0,c2,c0,2":"=r"(v)); return v;}
static void CleanDCacheMVA(TLinAddr a){asm volatile("mcr p15,0,%0,c7,c10,1"::"r"(a));}
static void Dsb(){asm volatile("mcr p15,0,%0,c7,c10,4"::"r"(0));}
static void InvTlbAll(){asm volatile("mcr p15,0,%0,c8,c7,0"::"r"(0));}
static void Isb(){asm volatile("mcr p15,0,%0,c7,c5,4"::"r"(0));}

// identity-maps a 1 mb section covering phys aP as normal executable in TTBR0.
// returns the L1 chunk + index + old descriptor, or NULL
static DPlatChunkHw* IdMapExec(TPhysAddr aP, TUint32& aIdx, TUint32& aOld){
	TUint32 n=Ttbcr()&0x7;
	TUint32 l1size=0x4000u>>n;
	TPhysAddr l1phys=Ttbr0()&~(l1size-1);
	aIdx=(aP>>20);
	DPlatChunkHw* cl=NULL;
	if(DPlatChunkHw::New(cl, l1phys, (TInt)l1size, EMapAttrSupRw|EMapAttrCachedMax)!=KErrNone){return NULL;}
	volatile TUint32* l1=(volatile TUint32*)cl->LinearAddress();
	aOld=l1[aIdx];
	l1[aIdx]=(aP&0xFFF00000u)|(1u<<10)|0x8u|0x4u|0x2u; // normal exec
	CleanDCacheMVA((TLinAddr)&l1[aIdx]);
	Dsb(); InvTlbAll(); Isb();
	return cl;
}

// E5 handoff block for the linux PA_SWD bridge (secure_wdt.c), version 2.
// inside the ram log's MB (no-map in e5.dts, and e5logs brings it back in
// klog.bin). layout (words): 0 magic, 1 version 2, 2 ttbr0, 3 ttbr1, 4 ttbcr,
// 5 dacr, 6 contextidr, 7 sctlr, 8 prrr, 9 nmrr, 0x20+2i/0x21+2i {va, L1 desc}
// of the 8 ISASW MBs, 0x400.. (byte 0x1000) the 16 kb kernel L1 (ttbr1),
// byte 0x5000+i*0x400 the 1 kb L2 table of MB i (zero if not a coarse table)
static const TUint32 KIsahPhys=RB_LOGPHYS+0xf1000u, KIsahSize=0x7000u, KIsahMagic=0x48415349u;
// c6300000.. isasw code, c6800000.. data, c6b00000 secure pool (0x1ffe0000)
static const TUint32 KIsahMb[8]={0xc63u, 0xc64u, 0xc65u, 0xc66u, 0xc68u, 0xc69u, 0xc6au, 0xc6bu};
static TUint32 Cp15Ttbr1(){TUint32 v; asm volatile("mrc p15,0,%0,c2,c0,1":"=r"(v)); return v;}

class DE5BootChan : public DLogicalChannelBase{
	public:
		DE5BootChan() : iBootChunk(NULL), iBootPhys(0), iBootVirt(0), iBootSize(0), iBootAlloc(0), iIsahChunk(NULL), iIsahClaimed(EFalse){
#ifdef RB_E72
			iListChunk=NULL; iListPhys=0; iList=NULL; iNPages=0; iHeld=NULL; iNHeld=0; iGot=0; iFixed=0; iL2Base=0;
#endif
		}
		// a booter that quits after AllocBoot must give the block back
		virtual ~DE5BootChan(){ReleaseBoot(); ReleaseIsah();}
		// the handoff block stays mapped + claimed until the boot (symbian must
		// not hand the page out between SaveIsah and Boot)
		void ReleaseIsah(){
			if(iIsahChunk){iIsahChunk->Close(NULL); iIsahChunk=NULL;}
			if(iIsahClaimed){Epoc::FreePhysicalRam(KIsahPhys, KIsahSize); iIsahClaimed=EFalse;}
		}
		void ReleaseBoot(){
			if(iBootChunk){iBootChunk->Close(NULL); iBootChunk=NULL;}
			if(iBootAlloc){Epoc::FreePhysicalRam(iBootPhys, iBootAlloc); iBootAlloc=0;}
			iBootSize=0;
#ifdef RB_E72
			if(iList){
				for(TUint32 i=0; i<iNPages; ++i){if(iList[i]){Epoc::FreePhysicalRam(iList[i], 0x1000);}}
			}
			if(iListChunk){iListChunk->Close(NULL); iListChunk=NULL;}
			if(iListPhys){Epoc::FreePhysicalRam(iListPhys, (TInt)KE72ListBytes); iListPhys=0;}
			iList=NULL; iNPages=0;
			if(iHeld){
				for(TUint32 i=0; i<iNHeld; ++i){Epoc::FreePhysicalRam(iHeld[i], 0x1000);}
				Kern::Free(iHeld); iHeld=NULL;
			}
			iNHeld=0; iGot=0; iFixed=0;
#endif
		}
#ifdef RB_E72
		// scatter boot: the blob lives in single 4 kb pages, the list (phys of
		// page i) in one contiguous uncached block; tramp_scatter copies it to
		// KE72Target with the mmu off
		static const TUint32 KE72Target=0x11600000u;
		static const TUint32 KE72MaxPages=0x1000u; // 16 mb
		static const TUint32 KE72ListBytes=KE72MaxPages*4;
		DPlatChunkHw* iListChunk;
		TPhysAddr iListPhys;
		volatile TUint32* iList;
		TUint32 iNPages;
		TPhysAddr* iHeld;  // free target pages already taken by another slot
		TUint32 iNHeld;
		TUint32 iGot;      // slots backed (diagnostics)
		TUint32 iFixed;    // of those already in place (no copy)
		TUint32 iL2Base;   // L2 controller phys if recognised (SaveIsah), else 0
		TPhysAddr GetSlot(TUint32 aSlot);
		TPhysAddr AllocOutside(TUint32 aBytes, TInt aAlign);
		TInt AllocScatter(TUint32 aSize, TAny* a2);
		TInt LoadScatter(TUint32 aOff, const TUint8* aSrc, TUint32 aLen);
		TInt BootScatter(TUint32 aDtbOff);
#endif
		DPlatChunkHw* iBootChunk;
		TPhysAddr iBootPhys;
		TLinAddr iBootVirt;
		TUint32 iBootSize; // mapped
		TInt iBootAlloc;   // allocated/claimed, >= iBootSize
		DPlatChunkHw* iIsahChunk;
		TBool iIsahClaimed;
	protected:
		virtual TInt DoCreate(TInt, const TDesC8*, const TVersion&){return KErrNone;}
		virtual TInt Request(TInt aFunction, TAny* a1, TAny* a2);
		TInt AllocBoot(TAny* a1, TAny* a2);
		TInt ReadPhys(TUint32 aPhys, TAny* aDes);
		TInt SaveIsah(TAny* aDes);
};

// same ladder and window as e6bfix (the E5 kernel gets the same in-place Image
// layout): biggest block first, base in [KLo, KHi], end <= the ram log
static const TUint32 KSizes[]={0xa000000u, 0x9000000u, 0x8000000u, 0x7000000u, 0x6000000u, 0x5000000u, 0x4000000u, 0x3000000u, 0x2000000u, 0x1800000u, 0x1000000u}; // last two: E72 (16 mb chunk)
static const TUint32 KLo=0x11600000u, KHi=0x1a000000u;
static const TInt KNSizes=(TInt)(sizeof(KSizes)/sizeof(KSizes[0]));

TInt DE5BootChan::AllocBoot(TAny* a1, TAny* a2){
	TUint32 req=0;
	TInt rr=Kern::ThreadRawRead(&Kern::CurrentThread(), a1, &req, 4);
	if(rr!=KErrNone){return rr;}
	ReleaseBoot();
	TUint32 size=0;
	TInt r=KErrNoMemory;
#ifdef RB_IMAGE_BOOT
	// 1. ladder. out-of-window blocks are held so the next size lands elsewhere
	for(TInt round=0; r!=KErrNone && round<3; ++round){
		if(round>0){NKern::Sleep(500);} // let symbian drop what it can, no defrag on 9.3
		TPhysAddr held[4];
		TUint32 heldsz[4];
		TInt nheld=0;
		for(TInt k=0; r!=KErrNone && k<KNSizes; ++k){
			TPhysAddr p=0;
			if(Epoc::AllocPhysicalRam((TInt)KSizes[k], p, 21)!=KErrNone){continue;}
			if(p>=KLo && p<=KHi && p+KSizes[k]<=RB_LOGPHYS){iBootPhys=p; size=KSizes[k]; r=KErrNone;}
			else if(nheld<4){held[nheld]=p; heldsz[nheld++]=KSizes[k];}
			else{Epoc::FreePhysicalRam(p, (TInt)KSizes[k]);}
		}
		for(TInt i=0; i<nheld; ++i){Epoc::FreePhysicalRam(held[i], (TInt)heldsz[i]);}
	}
	// 2. claim a window that is free right now, highest base first. Claim only
	// succeeds on pages the ram allocator has free, so nothing live is taken
	for(TInt k=0; r!=KErrNone && k<KNSizes; ++k){
		for(TUint32 p=KHi; r!=KErrNone && p>=KLo; p-=0x100000u){
			if(p+KSizes[k]>RB_LOGPHYS){continue;}
			if(Epoc::ClaimPhysicalRam(p, (TInt)KSizes[k])==KErrNone){iBootPhys=p; size=KSizes[k]; r=KErrNone;}
		}
	}
	if(r!=KErrNone){return KErrNoMemory;}
	// everything stays allocated (no symbian buffers in linux's ram), only the
	// first 32 mb (Image + dtb) get mapped
	TInt alloc=(TInt)size;
	if(size>0x2000000u){size=0x2000000u;}
#else
	size=(req+0xFFFFFu)&~0xFFFFFu;
	r=Epoc::AllocPhysicalRam((TInt)size, iBootPhys, 20);
	if(r!=KErrNone){return r;}
	TInt alloc=(TInt)size;
#endif
	r=DPlatChunkHw::New(iBootChunk, iBootPhys, (TInt)size, EMapAttrSupRw|EMapAttrCachedMax);
	if(r!=KErrNone){
		Epoc::FreePhysicalRam(iBootPhys, alloc);
		iBootPhys=0;
		return r;
	}
	iBootVirt=iBootChunk->LinearAddress();
	iBootSize=size;
	iBootAlloc=alloc;
	TUint32 out=(TUint32)iBootPhys; // the app passes a TUint32
	return Kern::ThreadRawWrite(&Kern::CurrentThread(), a2, &out, 4);
}

// maps aPhys.. (page aligned down) and copies the user descriptor's max length
// out of it. plain map first, if the mapper refuses a page the ram allocator
// owns, claim it for the copy (works when symbian holds it free, which is the
// whole point of picking a free log address)
TInt DE5BootChan::ReadPhys(TUint32 aPhys, TAny* aDes){
	TInt maxlen=Kern::ThreadGetDesMaxLength(&Kern::CurrentThread(), aDes);
	if(maxlen<=0){return KErrArgument;}
	TUint32 len=(TUint32)maxlen;
	TUint32 pageoff=aPhys&0xfff;
	TUint32 base=aPhys&~0xfffu;
	TUint32 msize=(pageoff+len+0xfff)&~0xfffu;
	TBool claimed=EFalse;
	DPlatChunkHw* c=NULL;
	TInt r=DPlatChunkHw::New(c, base, (TInt)msize, EMapAttrSupRw|EMapAttrCachedMax);
	if(r!=KErrNone){
		if(Epoc::ClaimPhysicalRam(base, (TInt)msize)!=KErrNone){return r;}
		claimed=ETrue;
		r=DPlatChunkHw::New(c, base, (TInt)msize, EMapAttrSupRw|EMapAttrCachedMax);
		if(r!=KErrNone){Epoc::FreePhysicalRam(base, (TInt)msize); return r;}
	}
	const TUint8* src=(const TUint8*)(c->LinearAddress()+pageoff);
	TUint8* stage=(TUint8*)Kern::Alloc(0x1000);
	if(!stage){
		c->Close(NULL);
		if(claimed){Epoc::FreePhysicalRam(base, (TInt)msize);}
		return KErrNoMemory;
	}
	TUint32 done=0;
	r=KErrNone;
	while(done<len){
		TUint32 n=len-done; if(n>0x1000){n=0x1000;}
		for(TUint32 i=0; i<n; ++i){stage[i]=src[done+i];}
		TPtrC8 p8(stage, (TInt)n);
		r=Kern::ThreadDesWrite(&Kern::CurrentThread(), aDes, p8, (TInt)done);
		if(r!=KErrNone){break;}
		done+=n;
	}
	Kern::Free(stage);
	c->Close(NULL);
	if(claimed){Epoc::FreePhysicalRam(base, (TInt)msize);}
	return r;
}

// read-only on symbian's side: copies the kernel L1 and the L2 tables of the
// ISASW windows into the handoff block. the block itself is free ram (ram log
// MB), claimed if the mapper refuses it. uncached so nothing is left in the
// caches when linux takes over
TInt DE5BootChan::SaveIsah(TAny* aDes){
#ifdef RB_E72
	const TInt KOutWords=14; // + L2 cache id/ctrl/aux
#else
	const TInt KOutWords=11;
#endif
	if(Kern::ThreadGetDesMaxLength(&Kern::CurrentThread(), aDes)<KOutWords*4){return KErrArgument;}
	if(!iIsahChunk){
		TInt r=DPlatChunkHw::New(iIsahChunk, KIsahPhys, (TInt)KIsahSize, EMapAttrSupRw|EMapAttrFullyBlocking);
		if(r!=KErrNone){
			if(Epoc::ClaimPhysicalRam(KIsahPhys, (TInt)KIsahSize)!=KErrNone){iIsahChunk=NULL; return r;}
			iIsahClaimed=ETrue;
			r=DPlatChunkHw::New(iIsahChunk, KIsahPhys, (TInt)KIsahSize, EMapAttrSupRw|EMapAttrFullyBlocking);
			if(r!=KErrNone){iIsahChunk=NULL; ReleaseIsah(); return r;}
		}
	}
	volatile TUint32* h=(volatile TUint32*)iIsahChunk->LinearAddress();
	h[0]=0; // not valid until the end
	for(TUint32 i=1; i<KIsahSize/4; ++i){h[i]=0;}
	TUint32 v;
	asm volatile("mrc p15,0,%0,c2,c0,0":"=r"(v)); h[2]=v;
	h[3]=Cp15Ttbr1();
	asm volatile("mrc p15,0,%0,c2,c0,2":"=r"(v)); h[4]=v;
	asm volatile("mrc p15,0,%0,c3,c0,0":"=r"(v)); h[5]=v;
	asm volatile("mrc p15,0,%0,c13,c0,1":"=r"(v)); h[6]=v;
	asm volatile("mrc p15,0,%0,c1,c0,0":"=r"(v)); h[7]=v;
	asm volatile("mrc p15,0,%0,c10,c2,0":"=r"(v)); h[8]=v;
	asm volatile("mrc p15,0,%0,c10,c2,1":"=r"(v)); h[9]=v;
	TUint32 out[KOutWords];
	out[0]=h[2]; out[1]=h[3]; out[2]=h[4];
#ifdef RB_E72
	// L2 outer cache (L210/L220/L310 id at +0, ctrl +0x100, aux +0x104), the
	// E5/E6 one sits at 0x20500000. only a recognised id arms the L2
	// invalidate in tramp_scatter
	{
		TUint32 id=0xffffffffu, ctrl=0, aux=0;
		DPlatChunkHw* l2=NULL;
		if(DPlatChunkHw::New(l2, 0x20500000u, 0x1000, EMapAttrSupRw|EMapAttrFullyBlocking)==KErrNone){
			volatile TUint32* l2r=(volatile TUint32*)l2->LinearAddress();
			id=l2r[0]; ctrl=l2r[0x100/4]; aux=l2r[0x104/4];
			l2->Close(NULL);
		}
		TUint32 part=(id>>6)&0xfu;
		iL2Base=((id>>24)==0x41u && part>=1 && part<=3) ? 0x20500000u : 0;
		h[10]=id; h[11]=ctrl; h[12]=aux;
		out[11]=id; out[12]=ctrl; out[13]=aux;
	}
#endif

	// the live kernel L1 (16 kb, ttbr1): map only, never claim symbian's own
	DPlatChunkHw* lc=NULL;
	TInt r=DPlatChunkHw::New(lc, h[3]&~0x3fffu, 0x4000, EMapAttrSupRw|EMapAttrCachedMax);
	if(r!=KErrNone){return r;}
	const volatile TUint32* l1=(const volatile TUint32*)lc->LinearAddress();
	for(TUint32 i=0; i<0x1000; ++i){h[0x400+i]=l1[i];}
	lc->Close(NULL);
	for(TInt i=0; i<8; ++i){
		TUint32 d=h[0x400+KIsahMb[i]];
		h[0x20+2*i]=KIsahMb[i]<<20;
		h[0x21+2*i]=d;
		out[3+i]=d;
		if((d&3)!=1){continue;} // section or fault: no L2 table
		DPlatChunkHw* tc=NULL;
		TUint32 pa=d&~0x3ffu;
		r=DPlatChunkHw::New(tc, pa&~0xfffu, 0x1000, EMapAttrSupRw|EMapAttrCachedMax);
		if(r!=KErrNone){return r;}
		const volatile TUint32* l2=(const volatile TUint32*)(tc->LinearAddress()+(pa&0xfffu));
		for(TUint32 j=0; j<0x100; ++j){h[0x1400+i*0x100+j]=l2[j];}
		tc->Close(NULL);
	}
	h[1]=2;
	Dsb();
	h[0]=KIsahMagic; // last, so a half-written block never looks valid
	Dsb();
	TPtrC8 p8((const TUint8*)out, sizeof(out));
	return Kern::ThreadDesWrite(&Kern::CurrentThread(), aDes, p8, 0);
}

#ifdef RB_E72
#include "tramp_scatter.hdr" // KTrampScatter[], KTrampScatterLen
typedef void (*TScatterFn)(TUint32 aList, TUint32 aPages, TUint32 aTarget, TUint32 aDtbOff);

// scatter boot (E72). slot i = 4 kb at KE72Target+i*4k. a slot is backed
// lazily on first load: a page symbian hands out INSIDE the target becomes the
// slot it already sits in (no copy needed, "fixed"); a page outside the target
// backs the slot being loaded and is copied there by tramp_scatter with the
// mmu off. a target page whose slot is already backed is held until the boot
// (nothing of symbian's may land there). no contiguous ram needed at all
TPhysAddr DE5BootChan::GetSlot(TUint32 aSlot){
	if(aSlot>=iNPages){return 0;}
	if(iList[aSlot]){return iList[aSlot];}
	const TUint32 lo=KE72Target, hi=KE72Target+iNPages*0x1000u;
	for(;;){
		TPhysAddr p=0;
		if(Epoc::AllocPhysicalRam(0x1000, p, 0)!=KErrNone){return 0;}
		if(p>=lo && p<hi){
			TUint32 s=(p-lo)>>12;
			if(!iList[s]){
				iList[s]=p; ++iGot; ++iFixed;
				if(s==aSlot){return p;}
				continue;
			}
			if(iNHeld<iNPages){iHeld[iNHeld++]=p; continue;}
			Epoc::FreePhysicalRam(p, 0x1000);
			return 0;
		}
		iList[aSlot]=p; ++iGot;
		return p;
	}
}

// contiguous block outside the target; whatever lands inside is held and
// given back afterwards (symbian hands out low addresses first = the target)
TPhysAddr DE5BootChan::AllocOutside(TUint32 aBytes, TInt aAlign){
	const TUint32 lo=KE72Target, hi=KE72Target+KE72MaxPages*0x1000u;
	const TInt KMaxHold=512;
	TPhysAddr* held=(TPhysAddr*)Kern::Alloc(KMaxHold*sizeof(TPhysAddr));
	if(!held){return 0;}
	TInt nh=0;
	TPhysAddr got=0;
	while(nh<KMaxHold){
		TPhysAddr p=0;
		if(Epoc::AllocPhysicalRam((TInt)aBytes, p, aAlign)!=KErrNone){break;}
		if(p+aBytes<=lo || p>=hi){got=p; break;}
		held[nh++]=p;
	}
	for(TInt i=0; i<nh; ++i){Epoc::FreePhysicalRam(held[i], (TInt)aBytes);}
	Kern::Free(held);
	return got;
}

// AllocBoot: only the list. on failure a2 gets a code: 0xE7100000 = no list
TInt DE5BootChan::AllocScatter(TUint32 aSize, TAny* a2){
	ReleaseBoot();
	TUint32 n=(aSize+0xfffu)>>12;
	if(n==0 || n>KE72MaxPages){return KErrArgument;}
	TUint32 out=0xE7100000u;
	iListPhys=AllocOutside(KE72ListBytes, 12);
	if(!iListPhys){Kern::ThreadRawWrite(&Kern::CurrentThread(), a2, &out, 4); return KErrNoMemory;}
	TInt r=DPlatChunkHw::New(iListChunk, iListPhys, (TInt)KE72ListBytes, EMapAttrSupRw|EMapAttrFullyBlocking);
	if(r!=KErrNone){iListChunk=NULL; ReleaseBoot(); return r;}
	iList=(volatile TUint32*)iListChunk->LinearAddress();
	for(TUint32 i=0; i<KE72MaxPages; ++i){iList[i]=0;}
	iHeld=(TPhysAddr*)Kern::Alloc(n*sizeof(TPhysAddr));
	if(!iHeld){ReleaseBoot(); return KErrNoMemory;}
	iNPages=n; iNHeld=0; iGot=0; iFixed=0;
	iBootPhys=KE72Target;
	iBootSize=n*0x1000u;
	out=(TUint32)KE72Target;
	return Kern::ThreadRawWrite(&Kern::CurrentThread(), a2, &out, 4);
}

// copies user data into the slots, one short uncached mapping per page.
// out of ram -> KErrNoMemory-1000-<slots backed so far>/16 so boot.log says how far it got
TInt DE5BootChan::LoadScatter(TUint32 aOff, const TUint8* aSrc, TUint32 aLen){
	if(!iList){return KErrNotReady;}
	if(aOff>iBootSize || aLen>iBootSize-aOff){return KErrArgument;}
	// pass 1: back every slot of the block. a flush in front of each page's write
	// is only needed once, after the LAST allocation (another symbian thread may
	// free a page with dirty L1 lines at any time, and GetSlot may hand it to us)
	TBool fresh=EFalse;
	for(TUint32 o=aOff, l=aLen; l;){
		TUint32 pg=o>>12, n=0x1000u-(o&0xfffu);
		if(n>l){n=l;}
		if(!iList[pg]){fresh=ETrue;}
		// out of ram: the slots backed so far stay in iList unflushed and would no
		// longer count as fresh, so this error must end the load: the app stops,
		// and a new attempt starts with AllocScatter, which empties the list
		if(!GetSlot(pg)){return -1000-(TInt)iGot;}
		o+=n; l-=n;
	}
	// symbian's dirty lines in L1 are flushed once, before our data goes in
	// uncached (see tramp_scatter.S); pages are ours now, nobody dirties them
	if(fresh){asm volatile("mcr p15,0,%0,c7,c14,0"::"r"(0)); Dsb();}
	// pass 2: one short uncached mapping per page
	while(aLen){
		TUint32 pg=aOff>>12, po=aOff&0xfffu, n=0x1000u-po;
		if(n>aLen){n=aLen;}
		TPhysAddr p=iList[pg];
		DPlatChunkHw* c=NULL;
		TInt r=DPlatChunkHw::New(c, p, 0x1000, EMapAttrSupRw|EMapAttrFullyBlocking);
		if(r!=KErrNone){return r;}
		r=Kern::ThreadRawRead(&Kern::CurrentThread(), aSrc, (TUint8*)(c->LinearAddress()+po), (TInt)n);
		c->Close(NULL);
		if(r!=KErrNone){return r;}
		aOff+=n; aSrc+=n; aLen-=n;
	}
	return KErrNone;
}

// tramp_scatter in its own page (outside the target), identity mapped, go
TInt DE5BootChan::BootScatter(TUint32 aDtbOff){
	// stage markers in the isah block (word 13..15, read back by e72logs even
	// without a reset): tells where a silent thread death happens
	volatile TUint32* st=iIsahChunk ? ((volatile TUint32*)iIsahChunk->LinearAddress())+13 : NULL;
#define RB_ST(n) do{if(st){st[0]=(n); Dsb();}}while(0)
	RB_ST(0xb0070001u);
	if(!iList){return KErrNotReady;}
	TPhysAddr sp=AllocOutside(0x1000, 0);
	if(!sp){return -2000;}
	if(st){st[1]=sp;}
	RB_ST(0xb0070002u);
	DPlatChunkHw* sc=NULL;
	if(DPlatChunkHw::New(sc, sp, 0x1000, EMapAttrSupRw|EMapAttrFullyBlocking)!=KErrNone){
		Epoc::FreePhysicalRam(sp, 0x1000);
		return -2001;
	}
	volatile TUint8* sb=(volatile TUint8*)sc->LinearAddress();
	for(TUint i=0; i<KTrampScatterLen; ++i){sb[i]=KTrampScatter[i];}
	*(volatile TUint32*)(sb+KTrampScatterLen-8)=iL2Base; // l2base word
	*(volatile TUint32*)(sb+KTrampScatterLen-4)=RB_LOGPHYS+0xff000u; // trace words
	RB_ST(0xb0070003u);
	TUint32 idx=0, old=0;
	DPlatChunkHw* cl=IdMapExec(sp, idx, old);
	if(!cl){sc->Close(NULL); Epoc::FreePhysicalRam(sp, 0x1000); return -2002;}
	if(st){st[2]=old;}
	RB_ST(0xb0070004u);
	Cache::IMB_Range((TLinAddr)sp, KTrampScatterLen);
	RB_ST(0xb0070005u);
	TUint32 first=*(volatile TUint32*)sp; // data read through the identity map
	if(st){st[2]=first;}
	RB_ST(0xb0070006u);

	NKern::DisableAllInterrupts(); // no symbian code runs after this
	RB_ST(0xb0070007u);
	TScatterFn fn=(TScatterFn)sp;
	fn((TUint32)iListPhys, iNPages, KE72Target, aDtbOff); // never returns
	return KErrNone; // unreachable
}
#endif

TInt DE5BootChan::Request(TInt aFunction, TAny* a1, TAny* a2){
#ifdef RB_E72
	if(aFunction==RRunBlob::EControlAllocBoot){
		TUint32 req=0;
		TInt rr=Kern::ThreadRawRead(&Kern::CurrentThread(), a1, &req, 4);
		if(rr!=KErrNone){return rr;}
		return AllocScatter(req, a2);
	}
	if(aFunction==RRunBlob::EControlLoadChunk){
		TLoadChunk c;
		TInt rr=Kern::ThreadRawRead(&Kern::CurrentThread(), a1, &c, sizeof(c));
		if(rr!=KErrNone){return rr;}
		return LoadScatter(c.iOffset, (const TUint8*)c.iSrc, c.iLen);
	}
	if(aFunction==RRunBlob::EControlBoot){
		TBootParams b;
		TInt rr=Kern::ThreadRawRead(&Kern::CurrentThread(), a1, &b, sizeof(b));
		if(rr!=KErrNone){return rr;}
		return BootScatter(b.iDtbOff);
	}
#endif
	if(aFunction==RRunBlob::EControlAllocBoot){return AllocBoot(a1, a2);}

	if(aFunction==RRunBlob::EControlReadPhys){return ReadPhys((TUint32)a1, a2);}

	if(aFunction==RRunBlob::EControlSaveIsah){return SaveIsah(a1);}

	if(aFunction==RRunBlob::EControlLoadChunk){
		if(!iBootChunk){return KErrNotReady;}
		TLoadChunk c;
		TInt rr=Kern::ThreadRawRead(&Kern::CurrentThread(), a1, &c, sizeof(c));
		if(rr!=KErrNone){return rr;}
		if(c.iOffset>iBootSize || c.iLen>iBootSize-c.iOffset){return KErrArgument;}
		return Kern::ThreadRawRead(&Kern::CurrentThread(), (const TAny*)c.iSrc, (TUint8*)(iBootVirt+c.iOffset), (TInt)c.iLen);
	}

	if(aFunction==RRunBlob::EControlBoot){
		if(!iBootChunk){return KErrNotReady;}
		TBootParams b;
		TInt rr=Kern::ThreadRawRead(&Kern::CurrentThread(), a1, &b, sizeof(b));
		if(rr!=KErrNone){return rr;}

		// make the whole boot chunk coherent for the mmu-off kernel
		for(TUint32 off=0; off<iBootSize; off+=32){CleanDCacheMVA(iBootVirt+off);}
		Dsb();

		// put tramp_boot in its own identity-mapped executable page and jump
		const TInt KSec=0x100000;
		TPhysAddr sp=0;
		if(Epoc::AllocPhysicalRam(KSec, sp, 20)!=KErrNone){return KErrNoMemory;}
		DPlatChunkHw* sc=NULL;
		if(DPlatChunkHw::New(sc, sp, KSec, EMapAttrSupRw|EMapAttrFullyBlocking)!=KErrNone){
			Epoc::FreePhysicalRam(sp, KSec);
			return KErrNoMemory;
		}
		volatile TUint8* sb=(volatile TUint8*)sc->LinearAddress();
		for(TUint i=0; i<KTrampBootLen; ++i){sb[i]=KTrampBoot[i];}
		TUint32 idx=0, old=0;
		DPlatChunkHw* cl=IdMapExec(sp, idx, old);
		if(!cl){sc->Close(NULL); Epoc::FreePhysicalRam(sp, KSec); return KErrGeneral;}
		Cache::IMB_Range((TLinAddr)sp, KTrampBootLen);

		NKern::DisableAllInterrupts(); // no symbian code runs after this
		TBootFn fn=(TBootFn)sp;
		fn((TUint32)iBootPhys+b.iZImageOff, b.iMach, (TUint32)iBootPhys+b.iDtbOff, b.iWdog); // never returns
		return KErrNone; // unreachable
	}
	return KErrNotSupported;
}

class DE5BootFactory : public DLogicalDevice{
	public:
		DE5BootFactory(){iVersion=TVersion(1, 0, 0); iParseMask=0;}
		virtual TInt Install(){return SetName(&KRunBlobName);}
		virtual void GetCaps(TDes8& aDes) const{
			TVersion v=iVersion;
			Kern::InfoCopy(aDes, (const TUint8*)&v, sizeof(v));
		}
		virtual TInt Create(DLogicalChannelBase*& aChannel){
			aChannel=new DE5BootChan;
			return aChannel ? KErrNone : KErrNoMemory;
		}
};

DECLARE_STANDARD_LDD(){
	return new DE5BootFactory;
}
