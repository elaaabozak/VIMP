// VIEngine, local rehearsal for the 1.0.2.1 title only.
// Task layout and lifecycle from the project's previous sync implementation,
// following VISE by letilav0 (MIT, see THIRD-PARTY.txt).
// The caller supplies the loader's TLS index. Never probe other TLS slots.
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <string.h>
typedef uint64_t U;
typedef uint32_t D;
typedef struct { U *args,*result; int count,pad; U scratch[28]; } Call;
typedef void (*Native)(Call *);
typedef struct { U image,end,code,limit,pin,unpin; Native fn[28]; U submit_car; } Api;
typedef struct {
    __declspec(align(16)) U holder[4];
    U heap, program;
    D token;
} Ticket;
static U word(U addr) { U v; memcpy(&v,(void*)addr,sizeof v); return v; }
static D read_u32(U addr) { D v; memcpy(&v,(void*)addr,sizeof v); return v; }
static int ptr(U x) { return x>=65536 && x<0x00007fff00000000ULL; }
static U block(D index) {
    U slots=__readgsqword(0x58);
    return ptr(slots) && index<4096 ? word(slots+8ULL*index) : 0;
}
static D token(const Api *api,Ticket *ticket,U tls) {
    U ctx=word(tls+0x1478);
    if(!ptr(ctx)||!ptr(word(ctx+0x40))||word(ctx+0x48)<word(ctx+0x40)) return 0;
    U vt=word(ctx);
    if(vt<api->image||vt+0x28>api->end||!ptr(vt)) return 0;
    U get=word(vt+0x20);
    if(get<api->code||get>=api->limit) return 0;
    U prog=((U(*)(U))get)(ctx);
    if(!ptr(prog)) return 0;
    if(ticket->program==prog && ticket->token) return ticket->token;
    D n=read_u32(prog+0x144);
    U table=word(prog+0x148);
    if(!n || n>64 || !ptr(table)) return 0;
    D remaining=524288;
    for(D i=0;i<n;++i){
        U row=table+24ULL*i, mod=word(row);
        D first=read_u32(row+16),end=read_u32(row+20);
        if(!ptr(mod)||first>=end||end-first>200000) continue;
        U records=word(mod+0x30);
        if(!ptr(records)) continue;
        for(D j=0;j<end-first;++j){
            if(!remaining--) return 0;
            if(word(records+136ULL*j+16)==0x50C400F33D4A0D55ULL){
                ticket->program=prog;
                return ticket->token=first+j;
            }
        }
    }
    return 0;
}
static U invoke_pair(const Api *api,D index,U *args,int n,U *pair){
    __declspec(align(32)) U cells[32]={0},out[8]={0};
    Call call={cells,out,n,0,{0}};
    memcpy(cells,args,n*sizeof(U));
    api->fn[index](&call);
    if(pair){pair[0]=out[0];pair[1]=out[1];}
    return out[0];
}
static U invoke(const Api *api,D index,U *args,int n){
    return invoke_pair(api,index,args,n,NULL);
}
// Restrict exception handling to invalid title data accesses in this bridge.
static int access_fault(D code){
    return code==EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
// 0 waiting for script context, 1 model requested, 2 pinned, -1 refused,
// -2 fault. Never retain the moving task pointer between script ticks.
int characters_begin(const Api *a,Ticket *t,D slot,U *args,int request){
    __try{
        if(t->holder[0]) return -2;
        if(!(invoke(a,3,args,1)&0xff)){
            if(request) invoke(a,2,args,1);
            return 1;
        }
        U tls=block(slot);
        if(!ptr(tls)) return 0;
        U heap=word(tls+0x1470);
        if(!ptr(heap)) return 0;
        args[13]=token(a,t,tls);
        if(!args[13]) return 0;
        U task=invoke(a,4,args,14);
        if(!ptr(task)) return -1;
        t->heap=heap;
        ((void(*)(U*,U))a->pin)(t->holder,task);
        return (D)t->holder[0] ? 2 : -2;
    }__except(access_fault(GetExceptionCode())){return -2;}
}
// Only release a completed task, on its owning script heap.
int characters_poll(const Api *a,Ticket *t,D slot,U *ped){
    __try{
        U tls=block(slot);
        if(!ptr(tls)||word(tls+0x1470)!=t->heap) return 0;
        D id=(D)t->holder[0],stride=read_u32(t->heap+0x161C);
        U slots=word(t->heap+0x1610);
        if(!id||!ptr(slots)||stride<8||stride>4096) return 0;
        U task=word(slots+(U)((id>>4)&0xffffff)*stride)&0x00ffffffffffffffULL;
        if(!ptr(task)) return 0;
        D status=(read_u32(task+16)>>16)&255;
        if(status<5) return 0;
        int ok=status==5&&!word(task+32)&&word(task+40);
        if(ok){ped[0]=word(task+40);ped[1]=word(task+48);}
        ((void(*)(U*,U))a->unpin)(t->holder,0);
        memset(t,0,sizeof *t);
        return ok ? 1 : -1;
    }__except(access_fault(GetExceptionCode())){return -2;}
}
int characters_action(const Api *a,D idx,U *args,int n){
    __try{
        if(idx<5||(idx>=16 && !(idx==26 && n==4))||n<2||n>12) return -1;
        if(!(invoke(a,5,args,2)&255))return 0;
        if(idx==6){
            __declspec(align(16)) U copy[2]={args[0],args[1]};
            U addr=(U)copy;
            invoke(a,6,&addr,1);
        }else if(idx!=5) invoke(a,idx,args,n);
        return 1;
    }__except(access_fault(GetExceptionCode())){return -1;}
}

int characters_yaw(const Api *a,U camera,float *yaw){
    __try{
        if(camera<a->code || camera>=a->limit)return 0;
        __declspec(align(32)) U cells[32]={2},out[8]={0};
        Call call={cells,out,1,0,{0}};
        ((Native)camera)(&call);
        memcpy(yaw,out+1,4);
        return *yaw>-100 && *yaw<100;
    }__except(access_fault(GetExceptionCode())){return 0;}
}
// Script-thread only. The model comes from the title's own Sultan spec.
typedef struct {
    U model;
    D randomType, reserved;
    void *variation;
    D variationHash;
    int region;
    float position[4], heading, groundOffset;
    unsigned char flags[24];
    float tuning, radius;
    U reserved1;
    D capacity,count,*mods,inlineMods[9],reserved2[3];
    float rotation[4];
    D scriptHash;
    int source;
    float extra;
    D reserved3;
} CarRequest;
typedef char check_request[sizeof(CarRequest)==192 ? 1 : -1];

static int find_car(const Api *a,U *point,U model,U *car){
    U args[5]={1};
    U set=invoke(a,17,args,1);
    if(!set)return -1;
    int found=0;
    __try{
        args[0]=point[0];args[1]=point[1];args[2]=0x40800000; // 4 metres
        args[3]=set;args[4]=2;
        invoke(a,21,args,5);
        int count=(int)invoke(a,19,&set,1);
        if(count<0||count>64)return -1;
        for(int i=0;i<count;i++){
            U key[2]={(U)i,set},item=invoke(a,20,key,2);
            U candidate[2]={0};
            if(!item||!invoke_pair(a,22,&item,1,candidate))continue;
            if(!(invoke(a,5,candidate,2)&255))continue;
            if(!model || invoke(a,1,candidate,2)==model){
                memcpy(car,candidate,16);
                found++;
            }
        }
    }__finally{invoke(a,18,&set,1);}
    return found;
}
// Any native of the title, for the replication: 1 done, 0 a fault inside it.
int characters_native(U handler,const U *args,int n,U *out){
    __declspec(align(32)) U cells[32]={0},result[8]={0};
    if(!handler||n<0||n>32)return 0;
    Call call={cells,result,n,0,{0}};
    memcpy(cells,args,n*sizeof(U));
    __try{
        ((Native)handler)(&call);
    }__except(access_fault(GetExceptionCode())){return 0;}
    memcpy(out,result,sizeof result);
    return 1;
}
// A weapon put in a character's inventory by the title's own two steps (nanoeray's trainer, MIT).
// Their addresses are this build's and their first bytes are checked. The request's number, or < 0.
int characters_give(const Api *a,const U *ped,D weapon,int ammo){
    static const unsigned char parse_is[]={0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x56,0x57,0x55,0x53,0x48,0x81,0xEC,0x28,0x02,0,0};
    static const unsigned char give_is[]={0x41,0x56,0x56,0x57,0x53,0x48,0x81,0xEC,0xA8,0x01,0,0};
    U base=a->image,parse=base+0x192da80,give=base+0x192d2a0,lock=base+0xaad44e0;
    __declspec(align(32)) unsigned char who[0x140]={0},opts[0x140]={0},got[0x140]={0},req[0x140]={0},res[0x140]={0};
    int mode=1,none=-1,other=-1,result=-1,locked=0;
    U tag=0xA1212100;
    __try{
        if(parse+32>a->end||lock>=a->end||memcmp((void*)parse,parse_is,sizeof parse_is)||memcmp((void*)give,give_is,sizeof give_is))return -100;
        memcpy(who,ped,16);
        memcpy(opts+0x10,&weapon,4);memcpy(opts+0x18,&mode,4);memcpy(opts+0x1C,&ammo,4);
        memcpy(got+0x78,&tag,8);
        memcpy(res,&none,4);
        ((void(*)(U))(base+0x4b40))(lock);
        locked=1;
        if(!((unsigned char(*)(void*,void*,void*))parse)(who,opts,got))result=-11;
        else if(got[0]==1)result=-12;
        else{
            req[0]=got[0];
            memcpy(req+0x28,got+0x28,0x5B);
            ((void(*)(void*,void*,int*,void*))give)(res,who,&other,req);
            memcpy(&result,res,4);
            if(result<=0)result=-13;
        }
    }__except(access_fault(GetExceptionCode())){result=-20;}
    if(locked)__try{((void(*)(U))(base+0x4d9dab0))(lock);}__except(access_fault(GetExceptionCode())){result=-21;}
    return result;
}
static int submit(const Api *,U,const U *,float);
// Asks for a vehicle of that model, loaded already: 1 taken, -1 refused.
int characters_vehicle(const Api *a,U model,const U *point){
    __try{
        return (invoke(a,3,&model,1)&255)?submit(a,model,point,0.5f):-1;
    }__except(access_fault(GetExceptionCode())){return -1;}
}
static int submit(const Api *a,U model,const U *point,float lift){
    __declspec(align(16)) CarRequest req={0};
    __declspec(align(16)) U callbacks[12]={0};
    req.model=model;req.region=-1;
    memcpy(req.position,point,12);
    req.position[2]+=lift;
    memcpy(&req.heading,point+2,4);
    req.flags[2]=req.flags[13]=1;
    req.radius=1.0f;req.capacity=9;req.mods=req.inlineMods;req.source=-1;
    int status=-1;
    D id=((D(*)(void*,const void*,int*))a->submit_car)(&req,callbacks,&status);
    return status==5 && id!=0xffffffff ? 1 : -1;
}
static int free_seats(const Api *a,U *car,int first){
    for(int i=first;i<3;i++){
        U check[3]={car[0],car[1],(D)i};
        if(!(invoke(a,23,check,3)&255))return 0;
    }
    return 1;
}
// Commands 0 prepare, 1 submit, 2 discover and enter, 3 drive,
// 4 observe exit, 5 retire. Only mutate a matching, unoccupied car
// or one occupied by the rehearsal driver alone.
int characters_car(const Api *a,D op,U *car,U *ped,U *local,U *point){
    __try{
        U model=car[2];
        if(op==0){
            U spec=0xe9ac8678; // joaat("sultan_base_spec")
            model=car[2]=invoke(a,16,&spec,1);
            if(!model)return -1;
            U load[2]={model,0};
            invoke(a,2,load,2);
            return 1;
        }
        if(!model)return -1;
        if(op==1){
            if(!(invoke(a,3,&model,1)&255))return 0;
            U scratch[2];
            if(find_car(a,point,0,scratch)!=0)return -1;
            return submit(a,model,point,0.3f);
        }
        if(op==2){
            U candidate[2];
            int n=find_car(a,point,model,candidate);
            if(!n)return 0;
            if(n!=1||!free_seats(a,candidate,-1))return -1;
            memcpy(car,candidate,16);
        }
        if(!car[0]||!(invoke(a,5,car,2)&255)||invoke(a,1,car,2)!=model)return -1;
        U check[5]={local[0],local[1],car[0],car[1],0};
        if((invoke(a,25,check,5)&255)||!free_seats(a,car,0))return -1;
        if(op==5){
            if(!free_seats(a,car,-1))return 0;
            __declspec(align(16)) U copy[2]={car[0],car[1]};
            U addr=(U)copy;
            invoke(a,27,&addr,1);
            return 1;
        }
        if(!ped[0]||!(invoke(a,5,ped,2)&255))return -1;
        if(op==2){
            U enter[8]={ped[0],ped[1],car[0],car[1],6000,0xffffffff,0x3f800000,1};
            invoke(a,24,enter,8);
            return 1;
        }
        check[0]=ped[0];check[1]=ped[1];
        int inside=(invoke(a,25,check,5)&255)!=0;
        if(op==4)return !inside;
        if(op!=3||!inside)return 0;
        U driver[3]={car[0],car[1],0xffffffff};
        if(invoke(a,23,driver,3)&255)return 0;
        U velocity[4]={car[0],car[1],point[0],point[1]};
        invoke(a,26,velocity,4);
        return 1;
    }__except(access_fault(GetExceptionCode())){return -1;}
}


// --- A vehicle's look and a character's clothes ----------------------------------------------------
// The game's own functions at their place in this build, each checked by its first bytes before any
// call; layouts as VIper and ReVIved-MP found them (GPL-3.0, see THIRD-PARTY.txt).
static int same(const Api *a,D rva,const unsigned char *want,size_t n){
    __try{
        return a->image+rva+n<=a->end && !memcmp((void*)(a->image+rva),want,n);
    }__except(access_fault(GetExceptionCode())){return 0;}
}
// 1: preset and fitted items read (the count in *n), 0: no look here, -100: another build.
int characters_look(const Api *a,const U *car,D *preset,D *items,int most,int *n){
    static const unsigned char entity_is[]={0x56,0x48,0x83,0xec,0x20,0xe8,0x56,0x71,0x0e,0x00,0x48,0x85,0xc0,0x74,0x1e,0x48,0x89,0xc6,0x48,0x8b,0x00,0xba,0x14,0x96};
    static const unsigned char part_is[]={0x89,0xc8,0x25,0x00,0x00,0x3e,0x00,0x3d,0x00,0x00,0x04,0x00,0x75,0x3a,0x81,0xe1,0xff,0xff,0x01,0x00,0x0f,0xaf,0x0d,0x79};
    static int known=-1;
    __declspec(align(16)) U handle[2]={car[0],car[1]};
    *n=0;
    if(known<0)known=same(a,0x00350170,entity_is,sizeof entity_is)&&same(a,0x04e68150,part_is,sizeof part_is);
    if(!known)return -100;
    __try{
        U entity=((U(*)(const U*))(a->image+0x00350170))(handle);
        if(!entity)return 0;
        U part=((U(*)(D))(a->image+0x04e68150))(read_u32(entity+0x9c));
        if(!part)return 0;
        *preset=read_u32(part+0x2e4);
        D count=read_u32(part+0x304);
        U list=word(part+0x308);
        if(count>(D)most)count=(D)most;
        if(list)for(D i=0;i<count;i++){
            U item=word(list+8ULL*i);
            if(item)items[(*n)++]=read_u32(item+0x20);
        }
        return 1;
    }__except(access_fault(GetExceptionCode())){*n=0;return 0;}
}
static int clothes_known(const Api *a){
    static const unsigned char enter_is[]={0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53,0x48,0x83,0xec,0x28};
    static const unsigned char leave_is[]={0x48,0x8b,0x01,0xff,0x49,0x10,0x75,0x2a,0x49,0xb8,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0x44,0x8d,0x48,0xff,0x48,0x89};
    static const unsigned char lookup_is[]={0x0f,0xb7,0xc1,0x3b,0x05,0x3b,0x10,0x13,0x05,0x73,0x21,0xc1,0xe0,0x07,0x48,0x8d,0x15,0x2b,0x10,0x13,0x05,0xc1,0xe9,0x10};
    static const unsigned char read_is[]={0x48,0x8d,0x0d,0xea,0x35,0x12,0x05,0xe8,0x6d,0x26,0x89,0xfd};
    static const unsigned char ask_is[]={0x41,0x56,0x56,0x57,0x53,0x48,0x81,0xec,0x98,0x00,0x00,0x00,0x89,0xce,0x48,0x8d,0x0d,0xd3,0xc6,0x0f,0x05,0x4d,0x89,0xce};
    static int known=-1;
    if(known<0)known=same(a,0x00004b40,enter_is,sizeof enter_is)&&same(a,0x04d9dab0,leave_is,sizeof leave_is)
        &&same(a,0x02772490,lookup_is,sizeof lookup_is)&&same(a,0x027724c7,read_is,sizeof read_is)&&same(a,0x027993d0,ask_is,sizeof ask_is);
    return known;
}
// The [hash, variant] pairs of a game outfit, read under its pool's lock: how many, < 0 when not read.
int characters_clothes(const Api *a,D outfit,D *pairs,int most){
    volatile int locked=0;
    int n=-1;
    if(!clothes_known(a))return -100;
    U lock=a->image+0x07895ab8;
    __try{
        ((void(*)(U))(a->image+0x4b40))(lock);
        locked=1;
        U entry=((U(*)(D))(a->image+0x02772490))(outfit);
        if(entry){
            D count=read_u32(entry+76);
            U items=word(entry+80);
            n=0;
            if(count>(D)most)count=(D)most;
            if(items){
                memcpy(pairs,(void*)items,8ULL*count);
                n=(int)count;
            }
        }
    }__except(access_fault(GetExceptionCode())){n=-1;}
    if(locked)__try{((void(*)(U))(a->image+0x4d9dab0))(lock);}__except(access_fault(GetExceptionCode())){n=-1;}
    return n;
}
// Starts streaming a game outfit in, without callbacks: 1 asked.
int characters_stream_clothes(const Api *a,D outfit){
    __declspec(align(16)) U done[4]={0},failed[4]={0};
    if(!clothes_known(a))return -100;
    __try{
        return ((unsigned char(*)(D,int,const U*,const U*))(a->image+0x027993d0))(outfit,6,done,failed)?1:0;
    }__except(access_fault(GetExceptionCode())){return -1;}
}
