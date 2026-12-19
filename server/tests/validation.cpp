#include "../validation.hpp"
#include <cassert>
#include "../replication.hpp"
int main() {
    using namespace validation;
    assert(flight("1\t1\t0\t30\t0\t0") && !flight("4\t1\t0\t30\t0\t0"));
    assert(!flight("0\t0\t0\t200\t1\t0") && !flight("0\t0\t0\tNaN\t0\t0"));
    assert(!flight("0\t0\t0\t0\t0\t0") && !flight("0\t0\t0\t30\t0\t0\t1"));
    assert(climate("1	40") && climate("0	0"));
    assert(!climate("nan	1") && !climate("-1	2") && !climate("1	41") && !climate("1	2	3"));
    assert(spin("1	-32	32") && !spin("33	1	0") && !spin("0	0	nan"));
    const std::string pos = "POS\t1\ta\t0\t0\t0\t0\t0\t33\t100\t0\t10\t0\t0\t0\t0\t0\t0\t1\t0\t0\t0\t0\tRID\t45\t-1";
    for (unsigned mask = 0; mask <= replication::All; ++mask) {
        std::string out;
        const auto launch = pos.substr(0,pos.find("\tRID")) + "\tFLIGHT\t1\t1\t0\t30\t0\t0";
        if (replication::filter(mask,launch,out)) {
            const auto& filtered = out.empty() ? launch : out;
            assert((filtered.find("\tFLIGHT\t1\t1\t0\t30\t0\t0") != std::string::npos) == bool(mask & replication::Equipment));
        }
        out.clear();
        const auto impact = pos + "\tSPIN\t1\t2\t3";
        if (replication::filter(mask, impact, out)) {
            const auto& filtered = out.empty() ? impact : out;
            const unsigned need = replication::Vehicles | replication::Velocity;
            assert((filtered.find("\tSPIN\t") != std::string::npos) == ((mask & need) == need));
        }
        out.clear();
        bool sent = replication::filter(mask, pos, out);
        assert(sent == bool(mask & replication::Players));
        if (sent) {
            const auto& line = out.empty() ? pos : out;
            assert((line.find("\tRID\t45\t-1") != std::string::npos) == bool(mask & replication::Vehicles));
        }
    }
    assert(syncVersion("1.4.0-s9") < syncVersion("1.4.0-s10"));
    std::array<Text,5> f;
    int key = 0;
    assert(signals("1\t1\t0\t4294967295\t30",f,key) && key==1);
    assert(!signals("1\t2\t0\t0\t0",f,key));
    assert(!signals("1\t1\t0\t4294967296\t0",f,key));
    assert(!signals("1\t1\t0\t0\t5",f,key));
    assert(!signals("1\t1\t0\t0\t2\t0",f,key));
    Point p{};
    assert(population("1,ab,0,0,0,1,150,-150,4,0,0,0,0,360,0,-360",p,true));
    assert(!population("1,ab,0,0,0,1,150.01,-150,4,0,0,0,0,360,0,-360",p,true));
    assert(population("1,ab,0,0,0,1,2,3,4,acab,0,bc,99,1,-2,90",p,true));
    assert(population("1,ab,0,0,0,1,2,3,4,0,0,0,0",p,true));
    for (auto tail : {"0,xx,0,0","0,0,0,0,1,2,361","0,0,0,0,1,nan,3","0,0,0,0,1,2,3,4"})
        assert(!population(std::string("1,ab,0,0,0,1,2,3,4,")+tail,p,true));
    assert(!population("1,ab,0,0,0,1,2,3,4,0",p,true));
    assert(!population("1,ab,0,0,0,1,2,3,4,ab,1",p,true));
    assert(position("0\t0\t0\t0\t0", p)==5);
    assert(position("0\t0\t0\t0\t0\t-1", p)==6);
    assert(position("0\t0\t0\t0\t0\t123\t200\t0\t1\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0", p)==20);
    assert(!position("0\t0\t0\t0\t0\t-1\t7", p));
    assert(!position("0\t0\t0\t0\t9999", p));
    assert(!position("0\t0\tNaN\t0\t0", p));
    p = {};
    assert(population("1,ab,0,0,0,1,2;2,af,1,1,1,1,2",p,false));
    assert(population("1,ab,0,0,0,1,2,3,4",p,true));
    assert(!population("1,ab,0,0,0,1,2;1,ab,1,1,1,1,2",p,false));
    assert(!population("1,ab,0,0,201,1,2,3,4",p,true));
    assert(prop("ff\t0\t0\t0\t1\t1\t1\t0\t0\t0\t1",p));
    assert(!prop("ff\t0\t0\t0\t1\t1\t999\t0\t0\t0\t1",p));
    assert(appearance("a:b,1:0",true) && !appearance("a:b,",true));
    assert(appearance("0\t",false) && appearance("ff\t1,2",false));
    assert(!appearance("0\t100000000",false));
    Combat combat;
    combat.observe("0\t0\t0\t0\t0\t0\t100\t0\t1\t0\t0\t0\t0\t0\t0\t0\t5\t0\t0\t0", 10);
    assert(combat.matches(5, 11) && !combat.matches(6, 11));
    combat.observe("0\t0\t0\t0\t0\t0\t100\t0\t1\t0\t0\t0\t0\t0\t0\t0\t6\t0\t0\t0", 30);
    assert(combat.matches(5, 530) && !combat.matches(5, 531));
    combat.observe("0\t0\t0\t0\t0", 540);
    assert(!combat.matches(6, 541));
    int id, damage;
    unsigned weapon;
    assert(hit("1\t30\t4294967295",id,damage,weapon));
    assert(hit("1\t30",id,damage,weapon) && !weapon);
    assert(!hit("1\t30\t-1",id,damage,weapon));
    assert(!hit("1\t30\t5\textra",id,damage,weapon));
    assert(!hit("1\t30x",id,damage,weapon));
}
