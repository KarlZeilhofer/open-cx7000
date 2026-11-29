#include "cx7000/native_profile.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cx7000;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class F>void reject(F fn,std::string_view expected){try{fn();}catch(const std::runtime_error& error){if(std::string_view(error.what()).find(expected)!=std::string::npos)return;throw;}throw std::runtime_error("Expected profile rejection: "+std::string(expected));}
void word(NativeBytes& b,unsigned at,unsigned value,unsigned width=4){for(unsigned i=0;i<width;++i)b.at(at+i)=std::uint8_t(value>>(8*i));}
unsigned number(const NativeBytes& b,unsigned at){return unsigned(b.at(at))|(unsigned(b.at(at+1))<<8)|(unsigned(b.at(at+2))<<16)|(unsigned(b.at(at+3))<<24);}
std::string esi(bool mailbox=false)
{
    const auto output_sm=mailbox?2:0,input_sm=mailbox?3:1;
    std::string xml="<EtherCATInfo><Vendor><Id>2</Id></Vendor><Descriptions><Devices><Device Physics=\"KK\"><Type ProductCode=\"123\" RevisionNo=\"456\" CheckRevisionNo=\"LW_EQ\">GenericMixed</Type>";
    xml+="<Fmmu OpOnly=\"true\">Outputs</Fmmu><Fmmu>Inputs</Fmmu>";
    if(mailbox)xml+="<Fmmu>MBoxState</Fmmu><Sm StartAddress=\"#x1000\" DefaultSize=\"128\" ControlByte=\"#x26\">MBoxOut</Sm><Sm StartAddress=\"#x1080\" DefaultSize=\"128\" ControlByte=\"#x22\">MBoxIn</Sm>";
    xml+="<Sm StartAddress=\"#x1100\" DefaultSize=\"4\" ControlByte=\"#x24\" OpOnly=\"true\">Outputs</Sm><Sm StartAddress=\"#x1180\" DefaultSize=\"3\" ControlByte=\"#x20\">Inputs</Sm>";
    xml+="<RxPdo Fixed=\"1\" Sm=\""+std::to_string(output_sm)+"\"><Index>#x1600</Index><Entry><Index>#x7000</Index><SubIndex>17</SubIndex><BitLen>32</BitLen><DataType>REAL</DataType></Entry></RxPdo>";
    xml+="<TxPdo Fixed=\"1\" Sm=\""+std::to_string(input_sm)+"\"><Index>#x1a00</Index><Entry><Index>#x6000</Index><SubIndex>1</SubIndex><BitLen>3</BitLen><DataType>BIT3</DataType></Entry><Entry><Index>0</Index><BitLen>5</BitLen></Entry><Entry><Index>#x6000</Index><SubIndex>17</SubIndex><BitLen>16</BitLen><DataType>INT</DataType></Entry></TxPdo>";
    xml+="<TxPdo Fixed=\"1\"><Index>#x1a01</Index><Exclude>#x1a00</Exclude><Entry><Index>#x6000</Index><SubIndex>17</SubIndex><BitLen>16</BitLen><DataType>INT</DataType></Entry></TxPdo>";
    if(mailbox)xml+="<Mailbox DataLinkLayer=\"true\"><CoE PdoAssign=\"1\"><InitCmd><Transition>IP</Transition><Index>#x8000</Index><SubIndex>1</SubIndex><Data>0100</Data><Comment>default engineering mode</Comment></InitCmd></CoE><FoE/></Mailbox><Eeprom><BootStrap>0010f400f410f400</BootStrap></Eeprom>";
    xml+="<Dc><OpMode><Name>DC</Name><AssignActivate>#x300</AssignActivate><CycleTimeSync0>1000000</CycleTimeSync0></OpMode></Dc></Device></Devices></Descriptions></EtherCATInfo>";
    return xml;
}
NativeBytes startup_template(bool output)
{
    NativeBytes payload(0x68+12+40+44+8,0);
    word(payload,0,payload.size());word(payload,4,0x68);word(payload,0x40,0x68,2);word(payload,0x38,0,2);word(payload,0x3a,1001,2);word(payload,0x3c,1,2);
    word(payload,0x68,12);word(payload,0x6c,4);word(payload,0x74,40);word(payload,0x78,6);word(payload,0x9c,44);word(payload,0xa0,10);word(payload,0xc8,8);word(payload,0xcc,8);
    std::vector<NativeStartupCommand> commands;
    const auto add=[&](std::string comment,unsigned reg,NativeBytes data,NativeBytes expected={}){
        NativeStartupCommand c;c.transition=5;c.station=1001;c.register_address=reg;c.command_flags=output?16:2;c.address_field=1;c.retries=3;c.data=std::move(data);c.expected=std::move(expected);c.flags=c.expected.empty()?0:4;c.comment=std::move(comment);commands.push_back(std::move(c));
    };
    add("check vendor id",0x508,NativeBytes(4),{2,0,0,0});add("check product code",0x508,NativeBytes(4),{123,0,0,0});
    add("check revision number (lo word)",0x502,NativeBytes(6));add("check revision number (lo word)",0x508,NativeBytes(2),{0,0});
    add("set physical address",0x10,{0xe9,3});add("set device state to PREOP",0x120,{2,0});add("clear sms",0x800,NativeBytes(8));
    if(output)add("clear output sm",0x800,NativeBytes(8));
    add(output?"set sm 0 (outputs)":"set sm 0 (inputs)",0x800,NativeBytes(8));add(output?"set fmmu 0 (outputs)":"set fmmu 0 (inputs)",0x600,NativeBytes(16));
    add("set device state to SAFEOP",0x120,{4,0});add("clear fmmu 0",0x600,NativeBytes(16));
    add("check device state for PREOP",0x130,NativeBytes(6),{2,0,0,0,0,0});
    return replace_native_startup(payload,commands);
}
void tests()
{
    const Identity id{2,123,456};const auto profile=parse_native_profile(esi(),id);
    check(profile.model=="GenericMixed"&&profile.sync_managers.size()==2&&profile.available_pdos.size()==3,"ESI profile was not parsed");
    check(profile.sync_managers[1].pdo_bits==24&&profile.sync_managers[1].pdos[0].entries[2].bit_offset==8,"PDO padding was lost");
    const auto selected_channels=native_profile_channels(std::span{&profile,1},false);
    check(selected_channels.size()==3&&selected_channels[0].type==Type::u8&&selected_channels[0].bit_length==3
          &&selected_channels[1].type==Type::i16&&selected_channels[1].bit_offset==8
          &&selected_channels[2].output&&selected_channels[2].type==Type::f32
          &&selected_channels[0].id=="ebus.1.tx.6656.24576.1", "Selected profile channel API differs from catalog conventions");
    auto invalid_boolean=esi();invalid_boolean.replace(invalid_boolean.find("BIT3"),4,"BOOL");
    const auto boolean_profile=parse_native_profile(invalid_boolean,id);
    reject([&]{native_profile_channels(std::span{&boolean_profile,1},false);},"non-scalar or incompatible");
    auto ambiguous=esi();
    for(const auto sm:{std::string(" Sm=\"0\""),std::string(" Sm=\"1\"")}){
        auto at=ambiguous.find(sm);while(at!=std::string::npos){ambiguous.erase(at,sm.size());at=ambiguous.find(sm);}
    }
    reject([&]{parse_native_profile(ambiguous,id);},"no unambiguous default");
    NativeProfileOptions description;description.description_only=true;
    const auto described=parse_native_profile(ambiguous,id,description);
    check(described.available_pdos.size()==3&&described.sync_managers.size()==2&&described.dc_modes.size()==1,
          "Ambiguous ESI metadata was not available for explicit selection");
    reject([&]{native_profile_channels(std::span{&described,1});},"description-only");
    reject([&]{native_process_map(std::span{&described,1});},"description-only");
    const auto regions=native_process_map(std::span{&profile,1});
    check(regions.size()==2&&regions[0].usage=="Outputs"&&regions[0].logical_address==0&&regions[0].byte_length==4
          &&regions[1].usage=="Inputs"&&regions[1].logical_address==4&&regions[1].bit_length==24,"Process regions differ");
    const auto fmmu=native_fmmu_register(0x12345678,13,0x1000,false,3);
    check(fmmu[0]==0x78&&fmmu[4]==2&&fmmu[6]==3&&fmmu[7]==7&&fmmu[11]==1&&fmmu[12]==1,"FMMU bit addressing differs");
    reject([&]{native_fmmu_register(0xffffffff,16,0x1000);},"FMMU register");
    reject([&]{parse_native_profile(esi(),Identity{2,123,457});},"exact terminal");
    NativeProfileOptions selection;selection.pdo_assignment[1]={0x1a01};
    reject([&]{parse_native_profile(esi(),id,selection);},"non-configurable");
    selection.pdo_assignment.clear();selection.pdo_assignment[3]={0x1a01};
    check(parse_native_profile(esi(true),id,selection).sync_managers[3].pdo_bits==16,"Explicit PDO selection ignored");
    selection.pdo_assignment[3]={0x1a00,0x1a01};reject([&]{parse_native_profile(esi(true),id,selection);},"exclude each other");
    auto mandatory=esi(true);
    mandatory.insert(mandatory.find("<RxPdo")+6," Mandatory=\"1\"");
    check(parse_native_profile(mandatory,id).sync_managers[2].pdos.size()==1,"Mandatory default PDO was not selected");
    NativeProfileOptions omit_mandatory;omit_mandatory.pdo_assignment[2]={};omit_mandatory.pdo_assignment[3]={0x1a00};
    reject([&]{parse_native_profile(mandatory,id,omit_mandatory);},"mandatory PDO");
    omit_mandatory.description_only=true;
    const auto mandatory_description=parse_native_profile(mandatory,id,omit_mandatory);
    check(mandatory_description.available_pdos[0].mandatory,"Description-only profile lost the mandatory PDO flag");
    mandatory=esi(true);mandatory.insert(mandatory.find("<TxPdo")+6," Mandatory=\"1\"");
    omit_mandatory={};omit_mandatory.pdo_assignment[3]={0x1a01};
    reject([&]{parse_native_profile(mandatory,id,omit_mandatory);},"mandatory PDO");
    selection={};selection.dc_mode="DC";check(parse_native_profile(esi(),id,selection).selected_dc->assign_activate==0x300,"DC selection ignored");
    const auto input=startup_template(false),output=startup_template(true);
    auto dc_profile=profile;
    NativeDcMode dc;dc.name="DC";dc.assign_activate=0x320;dc.cycle_factor0=1;dc.cycle_factor1=1;dc.shift_time_sync0=std::uint32_t(-900);
    dc_profile.selected_dc=resolve_native_dc_mode(dc,10000000,true);
    check(dc_profile.selected_dc->cycle_time_sync0==10000000&&dc_profile.selected_dc->cycle_time_sync1==0,
          "Task-relative DC timings differ from Windows reference");
    const auto dc_payload=synthesize_native_profile(input,output,dc_profile,regions);
    const auto dc_commands=read_native_startup(dc_payload);
    const auto dc_cycle=std::find_if(dc_commands.begin(),dc_commands.end(),[](const auto& c){return c.comment=="set DC cycle time";});
    const auto dc_start=std::find_if(dc_commands.begin(),dc_commands.end(),[](const auto& c){return c.comment=="set DC start time";});
    check(dc_cycle!=dc_commands.end()&&dc_cycle->data==NativeBytes({0x80,0x96,0x98,0,0,0,0,0})
          &&dc_start!=dc_commands.end()&&dc_start->data==NativeBytes({0x7c,0xfc,0xff,0xff,0xff,0xff,0xff,0xff}),
          "Native DC startup bytes differ from offline Windows probe");
    dc.cycle_factor0=-2;dc.cycle_factor1=-1;dc.shift_time_sync1=1000;
    const auto half=resolve_native_dc_mode(dc,10000000,true);
    check(half.cycle_time_sync0==5000000&&half.cycle_time_sync1==5001000,"Oversampling clock factor/delay differs");
    dc.shift_factor0=1;const auto shifted=resolve_native_dc_mode(dc,10000000,true);
    check(shifted.shift_time_sync0==4999100,"Sync0 shift factor is not relative to the Sync0 period");

    const auto generated=synthesize_native_profile(input,output,profile,regions);
    const auto commands=read_native_startup(generated);
    check(replace_native_startup(generated,commands)==generated,"Startup codec is not byte-exact");
    check(number(generated,0)==generated.size()&&number(generated,0x2c)==123,"Native identity was not patched");
    const auto data=std::find_if(commands.begin(),commands.end(),[](const auto& c){return c.comment=="set sm 1 (inputs)";});
    check(data!=commands.end()&&data->data[2]==3,"Generic process SM was not synthesized");
    auto truncated=generated;truncated.pop_back();reject([&]{read_native_startup(truncated);},"descriptor");
    const auto mailbox_profile=parse_native_profile(esi(true),id);const auto mailbox=encode_native_mailbox(mailbox_profile,1001);
    check(number(mailbox,0)==mailbox.size()&&mailbox[0x1e]==12&&mailbox[0x2a]==0xe9&&mailbox.size()>86,"CoE mailbox was not synthesized");
    auto input_only = mailbox_profile;
    input_only.mailbox->writes.clear();
    input_only.sync_managers[2].enabled = false;
    input_only.sync_managers[2].pdos.clear();
    input_only.sync_managers[3].pdos.resize(4, input_only.sync_managers[3].pdos.front());
    for (unsigned i = 0; i < 4; ++i) input_only.sync_managers[3].pdos[i].index = 0x1a00 + 2 * i;
    const auto non_ca = encode_native_mailbox(input_only, 1002);
    const std::vector<NativeBytes> expected_assignments{
        {0x20, 0x12, 0x1c, 0, 1, 0, 0, 0, 0},
        {0x20, 0x13, 0x1c, 0, 1, 0, 0, 0, 0},
        {0x20, 0x13, 0x1c, 1, 2, 0, 0, 0, 0x00, 0x1a},
        {0x20, 0x13, 0x1c, 2, 2, 0, 0, 0, 0x02, 0x1a},
        {0x20, 0x13, 0x1c, 3, 2, 0, 0, 0, 0x04, 0x1a},
        {0x20, 0x13, 0x1c, 4, 2, 0, 0, 0, 0x06, 0x1a},
        {0x20, 0x13, 0x1c, 0, 1, 0, 0, 0, 4},
    };
    unsigned cursor = 86;
    for (const auto& expected : expected_assignments) {
        const auto length = number(non_ca, cursor + 4);
        const auto request = std::span(non_ca).subspan(cursor + 32, length);
        check(number(non_ca, cursor) == 0x00030002 && number(non_ca, cursor + 12) == 3
              && std::ranges::equal(request, expected), "Default non-CA assignment differs from native EL3174 reference");
        cursor += 32 + length + number(non_ca, cursor + 8) + 1;
    }
    check(cursor == non_ca.size(), "Extra SDO download in the non-CA assignment");
    auto configurable=esi(true);
    configurable.replace(configurable.find("<CoE PdoAssign=\"1\">"),19,"<CoE PdoAssign=\"1\" PdoConfig=\"1\">");
    const auto fixed=configurable.find("<RxPdo Fixed=\"1\"");configurable[fixed+14]='0';
    const auto remapped=encode_native_mailbox(parse_native_profile(configurable,id),1001);
    bool mapping_found=false;
    for(unsigned cursor=86;cursor<remapped.size();){
        const auto request=cursor+32;
        const auto index=unsigned(remapped.at(request+1))|(unsigned(remapped.at(request+2))<<8);
        if(index==0x1600&&remapped.at(request+3)==1){
            check(number(remapped,request+4)==4&&number(remapped,request+8)==0x70001120,
                  "Configurable PDO mapping descriptor differs");mapping_found=true;
        }
        cursor+=32+number(remapped,cursor+4)+number(remapped,cursor+8)+1;
    }
    check(mapping_found,"Generic CoE PDO remapping was omitted");
    const auto mailbox_regions=native_process_map(std::span{&mailbox_profile,1});
    const auto mailbox_slave=synthesize_native_profile(input,output,mailbox_profile,mailbox_regions);
    check(read_native_startup(mailbox_slave).size()>commands.size()&&mailbox_slave[0x3c]==2,"Mailbox startup commands were not composed");
    const auto at=number(mailbox_slave,4)+12;
    check(std::equal(mailbox.begin(),mailbox.end(),mailbox_slave.begin()+at),"Mailbox extension differs from standalone encoder");
}
}
int main(){try{tests();}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
