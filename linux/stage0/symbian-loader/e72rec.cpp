// e72rec: an ECOM data recognizer whose only job is to start LinuxE72 early in Symbian's boot.
//
// Symbian's starter runs the startup list (and so LinuxE72) late: 77-88 s after power-on on the E72
// (E:\linux\autoboot.log, 2026-12-08). The AppArc server loads every data recognizer (ECOM interface
// 0x101F7D87) while Symbian is still starting, so this plugin's factory starts
// linuxe72_0xe1000072.exe with the argument "e72rec <tick>" and returns a recognizer that recognizes nothing.
// LinuxE72 then decides itself (E:\linux\autoboot, autoboot-once; boot_app.cpp RB_AUTOSTART) and waits
// for the modem. Only within the first KMaxUptime after power-on: AppArc loads recognizers again later
// (an install), and that must not start anything.
//
// apmime.dll is not in the SDK headers of this build, so the two classes below mirror apmstd.h/apmrec.h
// (Symbian 9.3). Checked against the E72 ROM 081.003 (artifacts/rom_core.bin):
// - ApMIME exports: 41 = CApaDataRecognizerType(TUid, TInt), 43/44 = its destructor, 33 = Reserved_1,
//   the ordinals that Pk5Recognizer.dll and IRFileRecognizer.dll import;
// - object size 296: the ROM destructor reads iDataRecognizerExtn at +292;
// - vtable D1, D0, CBase::Extension_, PreferredBufSize, SupportedDataTypeL, DoRecognizeL, Reserved_1
//   (Pk5Recognizer's vtable).
// AppArc creates recognizers inside a TRAP (apmime APMFNDR.CPP), so a leave only drops this one; a
// panic would take the AppArc server down, hence nothing here can panic.
#include <e32base.h>
#include <e32std.h>
#include <f32file.h>

const TInt KMaxDataTypeLength=256;
class TDataType{
public:
	IMPORT_C TDataType();
	IMPORT_C TDataType(const TDesC8& aDataType);
private:
	TBuf8<KMaxDataTypeLength> iDataType;
	TUid iUid;
};

class CDataRecognizerExtension;
class CApaDataRecognizerType : public CBase{
public:
	enum{ELow=-100};
	enum{ENotRecognized=KMinTInt};
	IMPORT_C ~CApaDataRecognizerType();
	IMPORT_C virtual TUint PreferredBufSize();
	IMPORT_C virtual TDataType SupportedDataTypeL(TInt aIndex) const=0;
protected:
	IMPORT_C CApaDataRecognizerType(TUid aUid, TInt aPriority);
private:
	IMPORT_C virtual void DoRecognizeL(const TDesC& aName, const TDesC8& aBuffer);
	IMPORT_C virtual void Reserved_1();
protected:
	const TUid iTypeUid;
	const TInt iPriority;
	TInt iCountDataTypes;
	TInt iConfidence;
	TDataType iDataType;
private:
	TInt iLock;
	CDataRecognizerExtension* iDataRecognizerExtn;
};
// the size apmime's own code works with (see above); a mismatch stops the build
typedef char KApaRecTypeSize[sizeof(CApaDataRecognizerType)==296 ? 1 : -1];

// ecom/implementationproxy.h
typedef void (*TProxyNewLPtr)();
struct TImplementationProxy{
	TUid iImplementationUid;
	TProxyNewLPtr iNewLFuncPtr;
};

const TUint32 KE72RecUid=0xE1000078;	// the dll (and the recognizer's type uid)
const TUint32 KE72RecImplUid=0xE1000079;	// the ECOM implementation
const TUint32 KMaxUptime=120000;	// ms after power-on
_LIT(KLoaderExe, "linuxe72_0xe1000072.exe");
_LIT(KLoaderArg, "e72rec");

class CE72Rec : public CApaDataRecognizerType{
public:
	CE72Rec() : CApaDataRecognizerType(TUid::Uid(KE72RecUid), ELow){iCountDataTypes=0;}
	// for the deleting destructor; a member, so the dll exports nothing but ordinal 1
	static void operator delete(TAny* aPtr){User::Free(aPtr);}
	TUint PreferredBufSize(){return 0;}
	TDataType SupportedDataTypeL(TInt) const{return TDataType();}
private:
	void DoRecognizeL(const TDesC&, const TDesC8&){iConfidence=ENotRecognized;}
	void Reserved_1(){}
};

static void LogTo(RFs& aFs, const TDesC& aName, const TDesC8& aLine){
	RFile f;
	TInt r=f.Open(aFs, aName, EFileWrite);
	if(r==KErrNotFound){r=f.Create(aFs, aName, EFileWrite);}
	if(r!=KErrNone){return;}
	TInt end=0;
	f.Seek(ESeekEnd, end);
	f.Write(aLine);
	f.Close();
}

// One line per load: when AppArc loaded the recognizer and what came of it, errors are ignored.
// E:\linux\e72rec.log only if the card is there already (it may be mounted after AppArc's first load);
// always D:\e72rec.log (the RAM drive, there from the start of the boot), which the loader moves into
// E:\linux\autoboot.log at its next run
static void Log(TUint32 aTick, TInt aResult){
	RFs fs;
	if(fs.Connect()!=KErrNone){return;}
	TBuf8<64> b;
	b.Format(_L8("tick=%u %s %d\n"), aTick, aTick>KMaxUptime ? "late, nothing started" : "start", aResult);
	LogTo(fs, _L("D:\\e72rec.log"), b);
	LogTo(fs, _L("E:\\linux\\e72rec.log"), b);
	fs.RSessionBase::Close();	// the 9.3 efsrv has no RFs::Close (ordinal 390 > its 351 exports)
}

static void StartLoader(){
	const TUint32 tick=User::NTickCount();
	TInt r=KErrNone;
	if(tick<=KMaxUptime){
		// "e72rec <tick>": the loader logs when the recognizer ran (this early the card, and so the log
		// below, is usually not there yet)
		TBuf<32> arg;
		arg.Format(_L("%S %u"), &KLoaderArg(), tick);
		RProcess p;
		r=p.Create(KLoaderExe, arg);
		if(r==KErrNone){
			p.Resume();
			p.Close();
		}
	}
	Log(tick, r);
}

static CApaDataRecognizerType* CreateRecognizerL(){
	StartLoader();
	return new(ELeave) CE72Rec;
}

static const TImplementationProxy KImplementationTable[]={
	{{KE72RecImplUid}, (TProxyNewLPtr)CreateRecognizerL}
};

EXPORT_C const TImplementationProxy* ImplementationGroupProxy(TInt& aTableCount){
	aTableCount=sizeof(KImplementationTable)/sizeof(KImplementationTable[0]);
	return KImplementationTable;
}

// the dll entry (uc_dll.cia jumps here): no static constructors to run
extern "C" TInt _E32Dll_Body(TInt){return 0;}
