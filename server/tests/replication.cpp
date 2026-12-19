#include "../replication.hpp"
#include <cassert>
using namespace replication;
int main() {
    unsigned bits=0;
    for (auto opt : options) {
        assert(!(bits & opt.bit) && channel(opt.name)==opt.bit);
        bits |= opt.bit;
    }
    assert(bits==All && channel("invalid")==0);
    const std::string pos="POS\t1\tMia\t1\t2\t3\t4\t5\t6\t7\t8\t9\t10\t11\t12\t13\t14\t15\t1023\t17\t18\t19\t20";
    std::string out;
    assert(filter(All,pos,out) && out.empty());
    assert(!filter(All^Players,pos,out));
    assert(filter(Players,pos,out));
    assert(out=="POS\t1\tMia\t1\t2\t3\t4\t0\t0\t1\t0\t9\t0\t0\t0\t0\t0\t0\t776\t0\t0\t0\t0");
    out.clear();
    assert(filter(All^Vehicles,"POS\t1\tMia\t1\t2\t3\t4\t5\t6\t7\t8",out));
    assert(out=="POS\t1\tMia\t1\t2\t3\t4\t5\t0\t7\t0");
    out.clear();
    assert(filter(All^Vehicles,"POS\t1\tVIMPBot\t1\t2\t3\t0\t0\t-1",out));
    assert(out=="POS\t1\tVIMPBot\t1\t2\t3\t0\t0\t0");
    out.clear();
    assert(filter(Players,pos+"\t21\t22\t23\t24",out));
    assert(out.substr(out.size()-8)=="\t-\t-\t-\t-");
    for (auto tag : {"VEH","VEHICLE","DMG","LOOK","CHAR","OUTFIT","PROP","TIME"}) assert(!filter(0,tag,out));
    for (auto tag : {"GONE","GAMEOK","HURT","VEHCLEAR","SESSION"}) assert(filter(0,tag,out));
    assert(!filter(All^Vehicles,"LOOK",out) && !filter(All^Players,"DMG",out));
    const std::string ride = "POS\t1\tMia\t1\t2\t3\t4\t5\t-1\t42";
    out.clear();
    assert(filter(All^Health,ride,out) && out == ride);
    out.clear();
    assert(filter(All^Vehicles,ride,out) && out == "POS\t1\tMia\t1\t2\t3\t4\t5\t0\t-");
}
