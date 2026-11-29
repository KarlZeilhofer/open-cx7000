#include "cx7000/native_topology.hpp"
#include "cx7000/io_compiler.hpp"
#include "../src/native_objects.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cx7000;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class F>void reject(F action){try{action();}catch(const std::runtime_error&){return;}throw std::runtime_error("Invalid native topology was accepted");}
void fixtures(const char* reference,const char* catalog)
{
    std::ifstream input(reference,std::ios::binary);check(bool(input),"Cannot open native topology reference fixture");
    const std::string original(std::istreambuf_iterator<char>{input},{});
    const std::vector<Identity> native_ids{{2,0x03ec3052,0x00120000},{2,0x07d83052,0x00120000},{2,0x07463052,0x00130000},{2,0x0b383052,0x00130000}};
    std::vector<std::vector<Identity>> lineups{native_ids,{native_ids.rbegin(),native_ids.rend()},
        {native_ids[0],native_ids[1]},
        {native_ids[0],native_ids[1],native_ids[2],native_ids[3],{2,0x0c883052,0x0010000a},{2,0x0d733052,0x00170000}},
        {{2,0x0c883052,0x0010000a},{2,0x0d733052,0x00170000}}};
    auto many=native_ids;for(unsigned i=0;i<32;++i)many.push_back({2,0x0d733052,0x00170000});lineups.push_back(std::move(many));
    lineups.push_back({native_ids[0],native_ids[1],native_ids[2],native_ids[3],{2,0x0d733052,0x00170000}});
    unsigned variant=0;
    for(const auto& ids:lineups){
        Bus bus;bus.physical_count=ids.size();
        for(unsigned i=0;i<ids.size();++i)bus.configured.push_back({i+1,1001+i,ids[i],0,8,{}});
        std::vector<NativeProfileOptions> options(ids.size());
        const bool dc=++variant==lineups.size();if(dc)options.back().dc_mode="DC";
        const auto profiles=load_native_profiles(catalog,ids,options);
        const auto topology=compile_native_topology(original,bus,profiles);
        verify_native_topology_replacement(original,topology.xml);
        verify_native_topology_replacement(topology.xml,original);
        auto planned=topology.bus;
        const auto channels=native_profile_channels(profiles);
        native::Project decoded(topology.xml);
        unsigned mailbox_bit=0;
        for(const auto& object:decoded.objects){
            const auto payload=object.field(0x03022002);
            if(payload.empty()||object.type!=0x03021011)continue;
            const auto mailbox=native::word(payload,4)+12;
            check(native::word(payload,mailbox+4)==1,"Missing native mailbox extension");
            check(native::word(payload,mailbox+0x20)==mailbox_bit,"Native mailbox status bit differs from the Windows assignment");
            const auto commands=read_native_startup(payload);
            const auto fmmu=std::find_if(commands.begin(),commands.end(),[](const auto& command){
                return command.comment.ends_with("(mailbox state)");
            });
            check(fmmu!=commands.end()&&native::word(fmmu->data,0)==0x09000000+mailbox_bit/8
                  &&native::word(fmmu->data,6,1)==mailbox_bit%8,"Native mailbox FMMU does not match its master status bit");
            ++mailbox_bit;
        }
        check(mailbox_bit==std::count_if(profiles.begin(),profiles.end(),[](const auto& profile){return profile.mailbox.has_value();}),
              "Native topology lost a mailbox status bit");
        for(const auto& object:decoded.objects)if(!object.field(0x03021003).empty()){
            const auto frames=object.values(0x03021003);
            if(ids.size()>30)check(frames.size()>=4,"Large typed lineup did not create multiple native frames");
            for(unsigned f=0;f<frames.size();++f){
                check(native::word(frames[f],32,2)==f*1536&&native::word(frames[f],36,2)==f,
                      "Native frame slot/index differs from Windows multi-frame reference");
                const auto wire=native::word(frames[f],18,2);
                check(wire<=1514&&native::word(frames[f],38,2)==((std::max(wire,60U)+24)*8+50)/100,
                      "Native Ethernet MTU/transmit duration differs");
            }
        }
        const auto compiled=compile_io_configuration(topology.xml,planned,channels,IoImageMode::extended);
        check(receiver_bindings(compiled).size()==channels.size(),"Generic native topology lost typed channels");
        verify_io_configuration_replacement(original,compiled);
        verify_io_configuration_replacement(compiled,original);
        check(compile_native_topology(original,bus,profiles).xml==topology.xml,"Native topology output is not deterministic");
        const auto again=compile_native_topology(topology.xml,topology.bus,profiles);
        verify_native_topology_replacement(topology.xml,again.xml);
        check(receiver_bindings(compile_io_configuration(again.xml,again.bus,channels,IoImageMode::extended)).size()==channels.size(),
              "Recompilation from a generated analog-only/multi-frame reference lost channels");
        auto changed=compiled;
        const auto system=changed.find("<System>");
        if(system!=std::string::npos){changed.insert(system+8,"<Unauthorized>1</Unauthorized>");reject([&]{verify_native_topology_replacement(original,changed);});}
        std::cout<<"Generic topology: "<<ids.size()<<" terminals, "<<channels.size()<<" typed channels; forward and rollback guards passed\n";
    }
}
}
int main(int argc,char** argv)
{
    try{
        reject([]{verify_native_topology_replacement("","");});
        reject([]{Bus bus;compile_native_topology("",bus,{});});
        reject([]{verify_native_topology_replacement("<TcBootProject Platform=\"Windows\"/>","<TcBootProject/>");});
        if(argc==3)fixtures(argv[1],argv[2]);
        else if(argc!=1)throw std::runtime_error("Usage: native_topology_test [CurrentConfig.xml ESI_DIRECTORY]");
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
