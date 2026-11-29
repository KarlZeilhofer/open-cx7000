#include "cx7000/native_topology.hpp"
#include "cx7000/boot_map.hpp"
#include "cx7000/native_startup_templates.hpp"
#include "native_objects.hpp"

#include <array>
#include <set>
#include <sstream>

namespace cx7000 {
namespace {
using namespace native;
constexpr unsigned slave_boot=0x03022002,pdo_directory=0x0302a00c,frames_tag=0x03021003,master_startup=0x03021002;
constexpr unsigned device_info=0x03008005,master_units=0x03021004,master_diagnostics=0x03021006;
constexpr unsigned sync_members=0x03023203,sync_wkc=0x03023204,sync_offsets=0x03023205,sync_size=0x03023207;
constexpr unsigned sync_image=0x03023201,sync_info=0x03023202,image_size=0x03000026;
constexpr unsigned input_copies=0x01020062,output_copies=0x01020063,copy_names=0x01028066;
constexpr unsigned source_image=0x03002030,destination_image=0x03002031;
struct Datagram { unsigned command{},address{},bytes{},wkc{},readers{},wire{};Bytes descriptor; };
struct Frame { Bytes header;std::vector<Datagram> datagrams; unsigned base{}, index{}, stride{}; };
Frame read_frame(Span data)
{
    require(data.size()>=52&&word(data,16,2)==14,"unsupported native cyclic-frame header");
    const auto count=word(data,34,2);
    require(data.size()==52ULL+46ULL*count,"native cyclic-frame extent mismatch");
    Frame frame{Bytes(data.begin(),data.begin()+52),{}};
    frame.stride=word(data,30,2);frame.base=word(data,32,2);frame.index=word(data,36,2);
    require(frame.stride>=1514&&frame.base==frame.index*frame.stride,"unsupported native frame buffer placement");
    unsigned wire=16;
    for(unsigned i=0;i<count;++i){
        const auto at=52+i*46;const auto record=part(data,at,46);const auto command=word(record,4,1),length=word(record,10,2)&0x7ff;
        require(word(record,20,2)==frame.base+wire&&word(record,18,2)==12+length,"invalid native datagram bounds");
        require(bool(word(record,10,2)&0x8000)==(i+1<count),"invalid native datagram chaining");
        frame.datagrams.push_back({command,word(record,6),length,word(record,16,2),word(record,24,2),frame.base+wire,Bytes(record.begin(),record.end())});
        wire+=12+length;
    }
    require(word(data,18,2)==wire&&(word(data,14,2)&0x7ff)==wire-16,"native wire length mismatch");
    return frame;
}
std::vector<Frame> read_frames(const Object& master)
{
    std::vector<Frame> frames;
    for(const auto& parameter:master.parameters)if(parameter.tag==frames_tag)require(parameter.flags==0,"unsupported native cyclic-frame parameter flags");
    for (const auto data : master.values(frames_tag)) {
        auto frame=read_frame(data);
        require(frame.index==frames.size(),"native frames are not ordered by their buffer index");
        if(!frames.empty())require(frame.stride==frames.front().stride,"native frame slot sizes differ");
        frames.push_back(std::move(frame));
    }
    require(!frames.empty(),"native master has no cyclic frames");
    return frames;
}

Bytes encode_frame(Frame frame)
{
    require(!frame.datagrams.empty()&&frame.datagrams.size()<=16,"unsupported native datagram count");
    Bytes result=frame.header;
    const auto stride=word(result,30,2),base=word(result,32,2),index=word(result,36,2);
    require(stride>=1514&&base==index*stride,"invalid generated native frame placement");
    unsigned wire=16;
    for(unsigned i=0;i<frame.datagrams.size();++i){
        auto& d=frame.datagrams[i];require(d.bytes<=0x7ff&&d.wkc<=0xffff&&d.readers<=0xffff,"native datagram field overflow");
        auto bytes=d.descriptor;require(bytes.size()==46,"invalid native datagram template");
        patch(bytes,4,d.command,1);patch(bytes,5,index,1);patch(bytes,6,d.address);patch(bytes,10,d.bytes|(i+1<frame.datagrams.size()?0x8000:0),2);
        patch(bytes,16,d.wkc,2);patch(bytes,18,12+d.bytes,2);patch(bytes,20,base+wire,2);patch(bytes,24,d.readers,2);
        result.insert(result.end(),bytes.begin(),bytes.end());d.wire=base+wire;wire+=12+d.bytes;
    }
    require(wire<=1514&&base+wire<=0xffff,"generated native Ethernet frame exceeds MTU or buffer-offset bounds");
    patch(result,14,0x1000|(wire-16),2);patch(result,18,wire,2);patch(result,34,frame.datagrams.size(),2);
    patch(result,38,((std::max(wire,60U)+24)*8+50)/100,2);
    return result;
}
const Object& find_field(const std::vector<Object>& objects,unsigned field)
{
    const Object* result=nullptr;
    for(const auto& object:objects)if(!object.field(field).empty()){require(!result,"ambiguous native object role");result=&object;}
    require(result,"missing native object role");return *result;
}
const Object& by_id(const std::vector<Object>& objects,unsigned id)
{
    const auto it=std::find_if(objects.begin(),objects.end(),[&](const auto& object){return object.id==id;});require(it!=objects.end(),"missing referenced native object");return *it;
}
Bytes words(std::span<const unsigned> values)
{
    Bytes bytes;for(const auto value:values)append(bytes,value);return bytes;
}
Object remove_field(const Object& original,unsigned removed)
{
    if(!original.fields.contains(removed))return original;
    Bytes bytes(original.bytes.begin(),original.bytes.begin()+180);append(bytes,0);append(bytes,0);append(bytes,word(original.bytes,188));
    std::vector<std::pair<std::size_t,unsigned>> ordered;
    for(const auto& [tag,extent]:original.fields)if(tag!=removed)ordered.emplace_back(extent.first,tag);
    std::sort(ordered.begin(),ordered.end());
    for(const auto& [at,tag]:ordered){append(bytes,word(original.bytes,at-12));append(bytes,tag);append(bytes,original.field(tag).size());const auto data=original.field(tag);bytes.insert(bytes.end(),data.begin(),data.end());bytes.resize((bytes.size()+3)&~std::size_t(3),0);}
    patch(bytes,176,bytes.size()-180);patch(bytes,180,bytes.size()-192);patch(bytes,184,ordered.size());return object(std::move(bytes));
}
std::size_t extension(Span payload,unsigned kind)
{
    auto at=std::size_t(word(payload,4));
    while(at<payload.size()){
        const auto size=word(payload,at);require(size>=8&&size<=payload.size()-at,"invalid slave extension extent");
        if(word(payload,at+4)==kind)return at;
        at+=size;
    }
    require(false,"missing slave extension");return 0;
}
unsigned mailbox(Span payload)
{
    const auto at=std::size_t(word(payload,4))+12;
    return word(payload,at+4)==1?1:0;
}
void xml_text(tinyxml2::XMLDocument& doc,tinyxml2::XMLElement* parent,const char* name,std::string_view value)
{
    auto* child=doc.NewElement(name);child->SetText(std::string(value).c_str());parent->InsertEndChild(child);
}
std::string pdo_xml(const NativeProfile& profile,std::span<const NativeProcessRegion> regions,unsigned image,unsigned first_byte,unsigned logical_base)
{
    tinyxml2::XMLDocument doc;auto* process=doc.NewElement("ProcessData");doc.InsertEndChild(process);
    for(const std::string usage:{"Outputs","Inputs"}){
        auto* direction=doc.NewElement(usage.c_str());
        for(const auto& region:regions)if(region.usage==usage){
            for(const auto& manager:profile.sync_managers)if(manager.usage==usage&&!manager.pdos.empty()){
                auto* sm=doc.NewElement("SyncMan");bool any=false;
                for(const auto& pdo:region.pdos)if(pdo.manager==manager.number){
                    auto* item=doc.NewElement("Pdo");item->SetAttribute("Fixed",pdo.fixed);item->SetAttribute("Mandatory",pdo.mandatory);item->SetAttribute("Sm",manager.number);
                    xml_text(doc,item,"Index",std::to_string(pdo.index));xml_text(doc,item,"Name",pdo.name);
                    for(const auto& entry:pdo.entries){
                        auto* field=doc.NewElement("Entry");xml_text(doc,field,"Index",std::to_string(entry.index));xml_text(doc,field,"SubIndex",std::to_string(entry.subindex));xml_text(doc,field,"BitLen",std::to_string(entry.bit_length));xml_text(doc,field,"Name",entry.name);xml_text(doc,field,"DataType",entry.data_type);
                        if(entry.index){
                            auto* ads=doc.NewElement("AdsInfo");auto* ams=doc.NewElement("AmsAddress");xml_text(doc,ams,"AmsPort","11");ads->InsertEndChild(ams);xml_text(doc,ads,"IndexGroup",std::to_string(image));
                            const auto bit=first_byte*8+(region.logical_address-logical_base)*8+entry.bit_offset;
                            require(bit<=0xffffff,"PDO address exceeds native bit-address format");
                            const bool byte_addressed=entry.bit_length>=8&&bit%8==0;
                            const auto area=usage=="Outputs"?(byte_addressed?0x81000000U:0xc1000000U)
                                :(byte_addressed?0x80000000U:0xc0000000U);
                            const auto address=area|(byte_addressed?bit/8:bit);
                            xml_text(doc,ads,"IndexOffset",std::to_string(static_cast<std::int32_t>(address)));xml_text(doc,ads,"Length",std::to_string((entry.bit_length+7)/8));field->InsertEndChild(ads);
                        }
                        item->InsertEndChild(field);
                    }
                    sm->InsertEndChild(item);any=true;
                }
                if(any)direction->InsertEndChild(sm);else doc.DeleteNode(sm);
            }
        }
        if(direction->FirstChild())process->InsertEndChild(direction);else doc.DeleteNode(direction);
    }
    tinyxml2::XMLPrinter printer;process->Accept(&printer);return {printer.CStr(),static_cast<std::size_t>(printer.CStrSize()-1)};
}
Bytes replace_xml(Span payload,std::string_view xml)
{
    const auto at=extension(payload,8);require(at+word(payload,at)==payload.size(),"process XML is not the final slave extension");
    Bytes bytes(payload.begin(),payload.begin()+at);append(bytes,8+xml.size());append(bytes,8);bytes.insert(bytes.end(),xml.begin(),xml.end());patch(bytes,0,bytes.size());return bytes;
}
Bytes device_registry(Span before,unsigned count,unsigned first_station,std::span<const std::string> names)
{
    require(before.size()>=24,"truncated device registry");const auto old_count=word(before,10,2),name_bytes=word(before,20);
    std::size_t at=24+name_bytes+2;require(old_count>1,"missing virtual coupler registry");const auto coupler_size=word(before,at,2);
    part(before,at,coupler_size);const auto prefix=at+coupler_size;at=prefix;
    const auto sample=part(before,at,20);Bytes result(before.begin(),before.begin()+prefix);
    for(unsigned i=0;i<count;++i){
        Bytes row(sample.begin(),sample.end());const auto& name=names[i];require(name.size()<32,"terminal instance name exceeds native startup capacity");
        patch(row,0,20+name.size()+2,2);patch(row,2,i+2,2);patch(row,6,first_station+i,2);patch(row,14,first_station+i,2);patch(row,16,name.size());
        row.insert(row.end(),name.begin(),name.end());row.push_back(0);row.push_back(0);result.insert(result.end(),row.begin(),row.end());
    }
    patch(result,0,result.size());patch(result,10,count+1,2);return result;
}
}

NativeTopologyResult compile_native_topology(std::string_view reference_xml,const Bus& bus,std::span<const NativeProfile> profiles)
{
    require(bus.physical_count&&*bus.physical_count==bus.configured.size()&&profiles.size()==bus.configured.size(),"complete physical scan and exact profiles are required");
    require(!profiles.empty()&&profiles.size()<0xffff,"native topology requires at least one terminal");
    Project project(reference_xml);
    const auto master=find_field(project.objects,frames_tag),sync=find_field(project.objects,sync_members);
    const auto image=word(sync.field(sync_image),0),info_id=word(sync.field(sync_info),0);
    const auto info=by_id(project.objects,info_id);
    const auto process_image=by_id(project.objects,image);
    require(word(process_image.field(image_size),0)>=1514&&word(process_image.field(image_size),4)>=1514,"native process buffers are smaller than a standard Ethernet frame");
    std::vector<Object> original;
    for(const auto& item:project.objects)if(!item.field(slave_boot).empty()){
        require(word(item.bytes,20)==master.id,"reference contains terminals from another master");original.push_back(item);
    }
    require(!original.empty(),"native reference has no startup framing");
    const auto first_station=word(original.front().field(slave_boot),0x3a,2);
    require(first_station&&first_station!=1000&&profiles.size()<0xffff-first_station,"terminal station address range is exhausted");
    for(unsigned i=0;i<profiles.size();++i)require(bus.configured[i].position==i+1&&bus.configured[i].identity==profiles[i].identity,"profile identities do not match the physical scan order");
    const auto previous_frames=read_frames(master);
    const auto& frame_template=previous_frames.front();
    const auto datagram=[&](unsigned command)->Datagram{
        for(const auto& frame:previous_frames)for(const auto& d:frame.datagrams)
            if(d.command==command&&(command!=10||d.wkc!=0xffff))return d;
        Datagram d;d.command=command;d.descriptor.assign(46,0);
        if(command==11){d.address=0x01000000;patch(d.descriptor,0,2);patch(d.descriptor,22,0x0c,2);}
        else if(command==10){d.address=0x01000800;patch(d.descriptor,0,3);patch(d.descriptor,22,0x0c,2);}
        else require(false,"native frame lacks a required control datagram");
        return d;
    };
    const auto output=datagram(11),input=datagram(10),broadcast=datagram(7);
    require(broadcast.address==0x01300000&&broadcast.bytes==2,"unsupported native AL-status datagram");
    std::optional<unsigned> wkc_base;
    for(const auto& slave:original){
        const auto payload=slave.field(slave_boot);const auto end=word(payload,4);
        const auto frame_index=word(payload,end+8,2),index=word(payload,end+10,1),bit=word(payload,extension(payload,10)+24);
        require(frame_index<previous_frames.size(),"invalid native slave frame index");
        const auto delta=previous_frames[frame_index].base*8+index;
        require(bit>=delta,"invalid native WKC bit reference");
        if(wkc_base)require(*wkc_base==bit-delta,"native WKC bit bases differ");else wkc_base=bit-delta;
    }
    require(wkc_base.has_value(),"missing native WKC bit base");
    std::vector<NativeBytes> startup_seeds;
    for(const auto& item:original){const auto payload=item.field(slave_boot);startup_seeds.emplace_back(payload.begin(),payload.end());}
    const auto platform_templates=derive_native_startup_templates(startup_seeds);
    const Span input_template=platform_templates.input,output_template=platform_templates.output;
    const auto cycle_ns=std::uint64_t(word(frame_template.header,20))*100;
    require(cycle_ns&&cycle_ns<=UINT32_MAX,"native task cycle exceeds supported DC timing");
    std::vector<NativeProfile> resolved_profiles(profiles.begin(),profiles.end());
    std::optional<unsigned> reference_clock;
    for(unsigned i=0;i<resolved_profiles.size();++i)if(resolved_profiles[i].selected_dc&&resolved_profiles[i].selected_dc->assign_activate){
        if(!reference_clock)reference_clock=i;
        resolved_profiles[i].selected_dc=resolve_native_dc_mode(*resolved_profiles[i].selected_dc,cycle_ns,*reference_clock==i);
    }
    profiles=resolved_profiles;
    auto regions=native_process_map(profiles);
    std::vector<std::vector<NativeProcessRegion>> grouped(profiles.size());
    std::vector<unsigned> starts(profiles.size()),frame_indices(profiles.size()),input_lengths(profiles.size()),output_lengths(profiles.size());
    unsigned mailboxes=0;
    for(unsigned i=0;i<profiles.size();++i){
        for(const auto& region:regions)if(region.position==i+1){
            auto& used=region.usage=="Outputs"?output_lengths[i]:input_lengths[i];
            require(region.byte_length<=0xffff&&used<=0xffff-region.byte_length,"one terminal process image exceeds 16-bit native lengths");
            used+=region.byte_length;
        }
        require(input_lengths[i]||output_lengths[i],"selected terminal has no default process PDOs");
        mailboxes+=profiles[i].mailbox.has_value();
    }
    const auto startup_data=master.field(master_startup);const auto mailbox_address=word(startup_data,0x36);
    const auto stride=frame_template.stride;
    const auto prefix_bytes=(mailboxes?12+(mailboxes+7)/8:0)+(reference_clock?32:0);
    require(prefix_bytes<=1514U-16-12-14,"native clock/mailbox control datagrams exceed one Ethernet frame");
    bool keep_empty=prefix_bytes<=1514U-16-12-14-24;
    const auto capacity=[&](unsigned index){return 1514U-16-12-14-(index==0?prefix_bytes+(keep_empty?24:0):0);};
    if(std::max(input_lengths.front(),output_lengths.front())>capacity(0))keep_empty=false;
    struct FramePlan{unsigned bytes{},readers{},writers{},combined{};};
    std::vector<FramePlan> plans(1);
    for(unsigned i=0;i<profiles.size();++i){
        const auto bytes=std::max(input_lengths[i],output_lengths[i]);
        if(bytes>capacity(plans.size()-1)-plans.back().bytes){
            plans.emplace_back();
            require(plans.size()*std::uint64_t(stride)<=0x10000,"native cyclic frame buffers exceed the 16-bit image-offset range");
        }
        require(bytes<=capacity(plans.size()-1),"one selected terminal PDO window exceeds a standard EtherCAT frame");
        frame_indices[i]=plans.size()-1;starts[i]=plans.back().bytes;
        plans.back().bytes+=bytes;plans.back().readers+=input_lengths[i]!=0;plans.back().writers+=output_lengths[i]!=0;
    }
    const auto logical_base=[&]{for(const auto& old_frame:previous_frames)for(const auto& d:old_frame.datagrams)if(d.command==12)return d.address;return output.address;}();
    for(unsigned i=0;i<profiles.size();++i){
        std::array<unsigned,2> used{};
        for(auto region:regions)if(region.position==i+1){
            auto& at=used[region.usage=="Outputs"];
            region.logical_address=logical_base+frame_indices[i]*0x800+starts[i]+at;
            const auto physical=word(region.fmmu_data,8,2);
            region.fmmu_data=native_fmmu_register(region.logical_address,region.bit_length,physical,region.usage=="Outputs");
            at+=region.byte_length;grouped[i].push_back(std::move(region));
        }
    }
    std::vector<Bytes> frame_records;
    std::vector<Frame> frames;
    std::vector<unsigned> first_data,process_wkc;
    for(unsigned f=0;f<plans.size();++f){
        Frame frame=frame_template;frame.datagrams.clear();
        patch(frame.header,32,f*stride,2);patch(frame.header,36,f,2);
        const auto special=[&](unsigned tag,unsigned command,unsigned address,unsigned bytes){
            Datagram d;d.command=command;d.address=address;d.bytes=bytes;d.wkc=0xffff;d.readers=0;d.descriptor.assign(46,0);
            patch(d.descriptor,0,tag);patch(d.descriptor,22,0x0e,2);patch(d.descriptor,26,0xffff,2);frame.datagrams.push_back(std::move(d));
        };
        if(!f&&reference_clock){special(10,0,mailbox_address,4);special(11,13,0x09100000U|((-*reference_clock)&0xffff),4);}
        if(!f&&mailboxes)special(30,10,mailbox_address,(mailboxes+7)/8);
        Datagram combined;combined.command=12;combined.address=logical_base+f*0x800;combined.bytes=plans[f].bytes;
        combined.wkc=plans[f].readers+2*plans[f].writers;combined.readers=plans[f].readers;combined.descriptor.assign(46,0);patch(combined.descriptor,0,1);patch(combined.descriptor,22,0x0c,2);
        plans[f].combined=frame.datagrams.size();frame.datagrams.push_back(combined);
        if(!f&&keep_empty){auto empty=output;empty.address=logical_base+0x800;empty.bytes=empty.wkc=empty.readers=0;frame.datagrams.push_back(empty);empty=input;empty.address=logical_base+0x1000;empty.bytes=empty.wkc=empty.readers=0;frame.datagrams.push_back(empty);}
        if(f+1==plans.size()){auto al=broadcast;al.wkc=profiles.size();al.readers=al.wkc;frame.datagrams.push_back(al);}
        else{Datagram nop;nop.descriptor.assign(46,0);patch(nop.descriptor,0,0x29);patch(nop.descriptor,22,0x0f,2);patch(nop.descriptor,26,0xffff,2);frame.datagrams.push_back(nop);}
        frame_records.push_back(encode_frame(frame));frames.push_back(read_frame(frame_records.back()));
        first_data.push_back(frames.back().datagrams[plans[f].combined].wire+10);
        process_wkc.push_back(*wkc_base+f*stride*8+plans[f].combined);
    }
    const auto native_image_bytes=static_cast<unsigned>(frames.size()*stride);
    std::set<unsigned> used_ids;for(const auto& item:project.objects)used_ids.insert(item.id);
    std::vector<unsigned> ids;for(const auto& item:original)ids.push_back(item.id);
    auto next_id=ids.back();while(ids.size()<profiles.size()){do{require(next_id!=UINT32_MAX,"native object identity space exhausted");++next_id;}while(used_ids.contains(next_id));require((next_id&0xffff0000)==(ids.front()&0xffff0000),"native terminal object namespace exhausted");ids.push_back(next_id);used_ids.insert(next_id);}ids.resize(profiles.size());
    std::vector<unsigned> offsets;std::vector<std::string> names;std::map<std::string,unsigned> instances;
    auto diagnostic=word(original.front().field(slave_boot),0x54)&0xffffff;
    const auto old_diagnostic=word(sync.field(sync_size),0);
    unsigned mailbox_bit=0;
    auto* insert_after=project.nodes.at(original.back().id);
    for(unsigned i=0;i<profiles.size();++i){
        const auto& profile=profiles[i];const auto instance=++instances[profile.model];const auto name=profile.model+(instance>1?"-"+std::to_string(instance):"");require(name.size()<32,"terminal instance name exceeds native field");names.push_back(name);offsets.push_back(diagnostic);
        auto payload=synthesize_native_profile(input_template,output_template,profile,grouped[i]);
        const auto old_automatic=word(payload,0x38,2),old_station=word(payload,0x3a,2),station=first_station+i,automatic=(-i)&0xffff;
        auto commands=read_native_startup(payload);
        for(auto& command:commands){
            if(command.station==old_automatic)command.station=automatic;else if(command.station==old_station)command.station=station;else require(false,"startup command contains an unrelated station address");
            if(command.comment=="set physical address"){require(command.data.size()==2,"invalid physical station write");patch(command.data,0,station,2);}
            if(command.comment.ends_with("(mailbox state)")){
                const auto data=native_fmmu_register(mailbox_address+mailbox_bit/8,1,0x080d,false,mailbox_bit%8);command.data.assign(data.begin(),data.end());
            }
        }
        payload=replace_native_startup(payload,commands);
        patch(payload,0x38,automatic,2);patch(payload,0x3a,station,2);patch(payload,0x48,i+1<profiles.size()?10:6,2);patch(payload,0x4a,profiles.size()-i-1,2);patch(payload,0x50,i?station-1:0,2);patch(payload,0x54,0x80000000U|diagnostic);
        std::fill(payload.begin()+8,payload.begin()+40,0);std::copy(name.begin(),name.end(),payload.begin()+8);
        const auto frame_index=frame_indices[i],combined_index=plans[frame_index].combined;
        const auto data_start=first_data[frame_index]+starts[i];
        const auto terminal_logical=logical_base+frame_index*0x800+starts[i];
        const auto startup_end=word(payload,4);patch(payload,startup_end+8,frame_index,2);payload[startup_end+10]=static_cast<std::uint8_t>(combined_index);payload[startup_end+11]=3;
        const auto identity_extension=extension(payload,6);std::fill(payload.begin()+identity_extension+8,payload.begin()+identity_extension+40,0);std::copy(name.begin(),name.end(),payload.begin()+identity_extension+8);
        if(profile.mailbox){
            const auto at=startup_end+12;
            require(word(payload,at+4)==1,"missing mailbox extension");
            // The master dispatches the cyclic mailbox acknowledgments by this bit index.
            patch(payload,at+0x20,mailbox_bit);
            patch(payload,at+0x2a,station,2);
            ++mailbox_bit;
        }
        const auto process_extension=extension(payload,10);require(word(payload,process_extension)==44,"unsupported native process extension size");
        patch(payload,process_extension+8,image);patch(payload,process_extension+12,data_start);patch(payload,process_extension+16,data_start);patch(payload,process_extension+20,output_lengths[i],2);patch(payload,process_extension+22,input_lengths[i],2);patch(payload,process_extension+24,process_wkc[frame_index]);patch(payload,process_extension+42,combined_index,2);
        unsigned last_bit=0;for(const auto& region:grouped[i])last_bit=std::max(last_bit,(region.logical_address-terminal_logical)*8+region.bit_length);
        payload[process_extension+37]=static_cast<std::uint8_t>(6|((last_bit%8)==0?8:0));
        const auto xml=pdo_xml(profile,grouped[i],image,data_start,terminal_logical);payload=replace_xml(payload,xml);
        auto cloned=remove_field(original[std::min<std::size_t>(i,original.size()-1)],pdo_directory);
        cloned=replace(cloned,{{slave_boot,std::move(payload)}});patch(cloned.bytes,0,profile.mailbox?0x03021011:0x03021010);patch(cloned.bytes,16,ids[i]);std::fill(cloned.bytes.begin()+48,cloned.bytes.begin()+176,0);std::copy(name.begin(),name.end(),cloned.bytes.begin()+48);cloned=object(std::move(cloned.bytes));
        if(i<original.size()){
            auto* data=project.nodes.at(original[i].id)->FirstChildElement("data");data->SetText(hex(cloned.bytes).c_str());
        }else{
            auto* command=project.nodes.at(original.back().id)->DeepClone(&project.document)->ToElement();require(command,"cannot clone native terminal command");command->FirstChildElement("data")->SetText(hex(cloned.bytes).c_str());project.commands->InsertAfterChild(insert_after,command);insert_after=command;
        }
        diagnostic+=profile.mailbox?10:2;
    }
    for(unsigned i=profiles.size();i<original.size();++i)project.commands->DeleteChild(project.nodes.at(original[i].id));
    Bytes members;for(const auto id:ids){append(members,id);append(members,0);}
    std::vector<unsigned> wkc;for(unsigned f=0;f<plans.size();++f)if(plans[f].readers||plans[f].writers)wkc.push_back(process_wkc[f]);const std::array<unsigned,1> diag{diagnostic};
    project.update(replace(sync,{{sync_members,members},{sync_offsets,words(offsets)},{sync_size,words(diag)},{sync_wkc,words(wkc)}}));
    auto info_sizes=Bytes(info.field(image_size).begin(),info.field(image_size).end());require(word(info_sizes,0)>=old_diagnostic,"native diagnostics image is smaller than slave status regions");patch(info_sizes,0,word(info_sizes,0)-old_diagnostic+diagnostic);
    patch(info_sizes,20,native_image_bytes);patch(info_sizes,24,native_image_bytes);project.update(replace(info,{{image_size,info_sizes}}));
    auto process_sizes=Bytes(process_image.field(image_size).begin(),process_image.field(image_size).end());patch(process_sizes,0,native_image_bytes);patch(process_sizes,4,native_image_bytes);project.update(replace(process_image,{{image_size,process_sizes}}));
    auto startup=Bytes(startup_data.begin(),startup_data.end());require(word(startup,14,2)==original.size(),"master startup station count differs");patch(startup,14,profiles.size(),2);patch(startup,0x3a,mailboxes,2);
    const auto clock_wire_time=[](const auto& schedule){return std::uint64_t(std::max(word(schedule.front().header,18,2),60U)+24)*80;};
    const bool previous_dc=(word(startup,50)&0x4008U)!=0;
    const auto wait=std::int64_t(word(startup,70))+300*(std::int64_t(profiles.size())-std::int64_t(original.size()))
        -(previous_dc?std::int64_t(clock_wire_time(previous_frames)):0)+(reference_clock?std::int64_t(clock_wire_time(frames)):0);
    require(wait>=0&&wait<=UINT32_MAX,"master startup wait overflows");patch(startup,70,wait);
    patch(startup,50,(word(startup,50)&~0x4008U)|(reference_clock?0x4008U:0U));
    auto diagnostics=Bytes(master.field(master_diagnostics).begin(),master.field(master_diagnostics).end());require(diagnostics.size()==20,"unsupported master diagnostics extent");patch(diagnostics,14,profiles.size(),2);
    const auto old_units=master.field(master_units);require(old_units.size()>=20&&word(old_units,10,2)==original.size(),"master SyncUnit station count differs");Bytes units(old_units.begin(),old_units.begin()+10);append(units,profiles.size(),2);
    for(unsigned i=0;i<profiles.size();++i){append(units,1,2);if(profiles[i].mailbox){units.insert(units.end(),old_units.begin()+4,old_units.begin()+10);append(units,first_station+i,2);}}
    units.insert(units.end(),old_units.end()-8,old_units.end()-2);append(units,profiles.size(),2);
    project.update(replace(master,{{master_startup,startup},{master_diagnostics,diagnostics},{master_units,units},{device_info,device_registry(master.field(device_info),profiles.size(),first_station,names)}},{{frames_tag,frame_records}}));
    // EtherCAT offsets changed. The following I/O compilation rebuilds these
    // copies from its complete typed scan. The independent onboard link stays.
    for(const auto& link:project.objects)if(link.type==0x01020060&&!link.field(destination_image).empty()&&word(link.field(destination_image),0)==image){project.update(replace(link,{{input_copies,{}},{output_copies,{}},{copy_names,Bytes{0}}}));}
    auto planned=bus;for(unsigned i=0;i<planned.configured.size();++i){planned.configured[i].station=first_station+i;planned.configured[i].model=profiles[i].model;}
    return {project.xml(),std::move(planned)};
}

namespace {
std::string canonical(const tinyxml2::XMLNode* node)
{
    if(!node)return {};
    if(node->ToText()&&std::string_view(node->Value()).find_first_not_of(" \t\r\n")==std::string_view::npos)return {};
    std::string value=node->Value();std::string result=std::to_string(value.size())+":"+value;
    if(const auto* element=node->ToElement()){
        std::map<std::string,std::string> attributes;for(auto* a=element->FirstAttribute();a;a=a->Next())attributes[a->Name()]=a->Value();
        for(const auto& [key,data]:attributes)result+="A"+std::to_string(key.size())+":"+key+std::to_string(data.size())+":"+data;
    }
    result+='[';for(auto* child=node->FirstChild();child;child=child->NextSibling())result+=canonical(child);result+=']';return result;
}
void equal_except(Span before,Span after,std::span<const std::pair<unsigned,unsigned>> ignored)
{
    require(before.size()==after.size(),"native fixed parameter extent changed");Bytes a(before.begin(),before.end()),b(after.begin(),after.end());
    for(const auto& [at,size]:ignored){part(a,at,size);std::fill_n(a.begin()+at,size,0);std::fill_n(b.begin()+at,size,0);}require(a==b,"native fixed parameter changed outside topology fields");
}
void validate_topology(const Project& project,const Object& master,const Object& sync)
{
    const auto frames=read_frames(master);
    const auto capacity=frames.size()*std::uint64_t(frames.front().stride);
    require(capacity<=0x10000,"native cyclic buffers exceed 16-bit offsets");
    const auto& process_image=by_id(project.objects,word(sync.field(sync_image),0));
    require(word(process_image.field(image_size),0)>=capacity&&word(process_image.field(image_size),4)>=capacity,"native process image is smaller than its frame buffers");
    using StationSet=std::set<unsigned>;
    std::vector<std::vector<StationSet>> input_stations,output_stations;
    unsigned broadcasts=0,mailbox_bytes=0;bool clock_pair=false;
    for(unsigned f=0;f<frames.size();++f){
        const auto& frame=frames[f];input_stations.emplace_back(frame.datagrams.size());output_stations.emplace_back(frame.datagrams.size());
        require(word(frame.header,48)==process_image.id,"native frame references another process image");
        for(unsigned d=0;d<frame.datagrams.size();++d){
            const auto& datagram=frame.datagrams[d];const auto tag=word(datagram.descriptor,0);
            require(word(datagram.descriptor,5,1)==f,"native datagram frame index differs");
            if(datagram.command==7){require(f+1==frames.size()&&d+1==frame.datagrams.size()&&datagram.address==0x01300000&&datagram.bytes==2,"native AL status is not the final datagram");++broadcasts;}
            else if(tag==10||tag==11){
                require(f==0&&d==tag-10&&datagram.bytes==4&&datagram.wkc==0xffff&&!datagram.readers,"invalid native DC master datagram");
                require(datagram.command==(tag==10?0U:13U),"invalid native DC operation");
                if(tag==11)clock_pair=true;
            }else if(datagram.command==0){require(tag==0x29&&d+1==frame.datagrams.size()&&f+1<frames.size()&&!datagram.bytes&&!datagram.wkc,"invalid native continuation NOP");}
            else if(datagram.command==10&&datagram.wkc==0xffff){require(f==0&&tag==30&&!datagram.readers,"invalid native mailbox-state datagram");mailbox_bytes+=datagram.bytes;}
            else require(datagram.command==10||datagram.command==11||datagram.command==12,"unsupported native cyclic command");
        }
    }
    require(broadcasts==1,"native cyclic schedule must finish with one AL-status broadcast");
    std::set<unsigned> wkc_bits,used_wkc;
    const auto wkc=sync.field(sync_wkc);require(wkc.size()%4==0,"invalid SyncUnit WKC table extent");
    for(unsigned i=0;i<wkc.size();i+=4)require(wkc_bits.insert(word(wkc,i)).second,"duplicate SyncUnit WKC bit");
    std::vector<const Object*> slaves;for(const auto& item:project.objects)if(!item.field(slave_boot).empty())slaves.push_back(&item);
    const auto count=slaves.size();require(count&&count<0xffff&&word(master.field(master_startup),14,2)==count&&word(master.field(master_diagnostics),14,2)==count,"native master terminal counts differ");
    const auto members=sync.field(sync_members),offsets=sync.field(sync_offsets);require(members.size()==count*8&&offsets.size()==count*4,"SyncUnit membership extent differs");
    auto diagnostic=word(slaves.front()->field(slave_boot),0x54)&0xffffff;
    unsigned boxes=0,clocks=0,reference_clocks=0,reference_index=0;
    std::optional<unsigned> wkc_base;
    const auto station0=word(slaves.front()->field(slave_boot),0x3a,2);
    for(unsigned i=0;i<count;++i){
        const auto& slave=*slaves[i];const auto data=slave.field(slave_boot);read_native_startup(data);
        require(word(slave.bytes,20)==master.id&&word(members,i*8)==slave.id&&!word(members,i*8+4),"SyncUnit member does not match native slave owner");
        require(word(data,0x38,2)==((-i)&0xffff)&&word(data,0x3a,2)==station0+i&&word(data,0x50,2)==(i?station0+i-1:0),"native slave is not in the generated linear station order");
        require(word(data,0x54)==(0x80000000U|diagnostic)&&word(offsets,i*4)==diagnostic,"native slave diagnostic offsets differ");
        require(word(data,0x4a,2)==count-i-1,"native slave downstream count differs");
        const auto process=extension(data,10);require(word(data,process)==44,"invalid native process extension");
        const auto output=word(data,process+20,2),input=word(data,process+22,2);
        const auto index=word(data,process+42,2),frame_index=word(data,word(data,4)+8,2);
        require(frame_index<frames.size()&&index<frames[frame_index].datagrams.size(),"slave process datagram reference is out of range");
        const auto& frame=frames[frame_index];const auto& datagram=frame.datagrams[index];
        require(datagram.command==10||datagram.command==11||datagram.command==12,"slave refers to a non-process datagram");
        require(word(data,process+8)==process_image.id,"native slave uses an unrelated process image");
        const auto base=datagram.wire+10;
        for(bool is_output:{false,true}){
            const auto length=is_output?output:input;if(!length)continue;
            const auto at=process+(is_output?12:16);
            require(word(data,at)>=base&&word(data,at)-base+length<=datagram.bytes,"native slave process range exceeds cyclic datagram");
            (is_output?output_stations[frame_index][index]:input_stations[frame_index][index]).insert(i);
        }
        const auto bit=word(data,process+24),delta=frame.base*8+index;
        require(bit>=delta&&wkc_bits.contains(bit),"native slave WKC reference is not registered");
        if(wkc_base)require(*wkc_base==bit-delta,"native frame WKC bases differ");else wkc_base=bit-delta;
        used_wkc.insert(bit);
        const auto box=mailbox(data);boxes+=box;diagnostic+=box?10:2;
        require(slave.type==(box?0x03021011U:0x03021010U),"native terminal class differs from its mailbox capability");
        if(box)require(word(data,word(data,4)+12+0x2a,2)==station0+i,"native mailbox station differs");
        for(auto at=std::size_t(word(data,4));at<data.size();at+=word(data,at))if(word(data,at+4)==2){
            require(word(data,at)==56&&word(data,at+8),"invalid native distributed-clock extension");++clocks;
            if(word(data,at+20)){require(word(data,at+20)==1,"invalid native reference-clock flag");++reference_clocks;reference_index=i;}
        }
    }
    require(wkc_bits==used_wkc,"SyncUnit contains unused or missing native WKC bits");
    require(word(master.field(master_startup),0x3a,2)==boxes&&mailbox_bytes>=(boxes+7)/8,"native mailbox counts differ");
    require(word(sync.field(sync_size),0)==diagnostic,"native diagnostic extent differs");
    const auto& info=by_id(project.objects,word(sync.field(sync_info),0));
    require(word(info.field(image_size),0)==diagnostic+8&&word(info.field(image_size),20)==word(process_image.field(image_size),0)
        &&word(info.field(image_size),24)==word(process_image.field(image_size),4),"native process/diagnostic image capacities differ");
    const auto dc_flags=word(master.field(master_startup),50)&0x4008;
    require(clock_pair==bool(clocks)&&reference_clocks==(clocks?1U:0U)&&dc_flags==(clocks?0x4008U:0U),"native master and slave distributed-clock configuration differ");
    if(clock_pair)require(frames.front().datagrams[1].address==(0x09100000U|((-reference_index)&0xffff)),"native ARMW reference-clock station differs");
    for(unsigned f=0;f<frames.size();++f)for(unsigned i=0;i<frames[f].datagrams.size();++i){
        const auto& d=frames[f].datagrams[i];if(d.wkc==0xffff||d.command==0)continue;
        if(d.command==7){require(d.wkc==count&&d.readers==count,"native AL working counter differs");continue;}
        const auto readers=input_stations[f][i].size(),writers=output_stations[f][i].size();
        const auto expected=d.command==12?readers+2*writers:readers+writers;
        require(d.wkc==expected,"native cyclic working counter differs from terminal directions");
        require(d.readers==(d.command==11?0:readers),"native cyclic input working counter differs");
    }
    require(word(master.field(device_info),10,2)==count+1&&word(master.field(master_units),10,2)==count,"native device registry counts differ");
}

}
void verify_native_topology_replacement(std::string_view current_xml,std::string_view candidate_xml)
{
    Project before(current_xml),after(candidate_xml);
    const auto& old_master=find_field(before.objects,frames_tag);const auto& old_sync=find_field(before.objects,sync_members);
    const auto& new_master=by_id(after.objects,old_master.id);const auto& new_sync=by_id(after.objects,old_sync.id);
    const auto info_id=word(old_sync.field(sync_info),0),process_id=word(old_sync.field(sync_image),0);
    std::set<unsigned> old_slaves,new_slaves;
    for(const auto& item:before.objects)if(!item.field(slave_boot).empty())old_slaves.insert(item.id);
    for(const auto& item:after.objects)if(!item.field(slave_boot).empty())new_slaves.insert(item.id);
    require(!old_slaves.empty()&&!new_slaves.empty(),"native topology must contain terminal startup objects");
    const auto& template_slave=by_id(before.objects,*old_slaves.begin());
    for(const auto& candidate:after.objects){
        if(new_slaves.contains(candidate.id)){
            const auto has_mailbox=mailbox(candidate.field(slave_boot));
            require(candidate.type==(has_mailbox?0x03021011U:0x03021010U)&&word(candidate.bytes,20)==old_master.id,"new native terminal has an unrelated class or owner");
            if(!old_slaves.contains(candidate.id))require(std::none_of(before.objects.begin(),before.objects.end(),[&](const auto& o){return o.id==candidate.id;}),"new terminal replaced an unrelated native object");
            const std::array<std::pair<unsigned,unsigned>,3> header_fields{{{0,4},{16,4},{48,128}}};
            equal_except(Span(template_slave.bytes).first(176),Span(candidate.bytes).first(176),header_fields);
            for(const auto& [tag,range]:candidate.fields)require(tag==slave_boot||tag==pdo_directory||(tag==0x03022001&&word(candidate.field(tag),0)==old_master.id),"new native terminal contains an unrelated parameter");
            for(const auto& command:read_native_startup(candidate.field(slave_boot))){
                require(command.station==word(candidate.field(slave_boot),0x38,2)||command.station==word(candidate.field(slave_boot),0x3a,2),"native startup command addresses another station");
                require(command.register_address<0x1000,"native startup register exceeds ESC control/register space");
            }
            continue;
        }
        const auto& previous=by_id(before.objects,candidate.id);
        require(previous.type==candidate.type,"native object class changed");
        if(previous.bytes.size()>=192&&candidate.bytes.size()>=192)require(word(previous.bytes,188)==word(candidate.bytes,188),"native parameter-block flags changed");
        require(std::equal(previous.bytes.begin(),previous.bytes.begin()+176,candidate.bytes.begin(),candidate.bytes.begin()+176),"non-terminal object header changed");
        std::set<unsigned> tags;for(const auto& [tag,range]:previous.fields)tags.insert(tag);for(const auto& [tag,range]:candidate.fields)tags.insert(tag);
        for(const auto tag:tags){
            const auto a=previous.field(tag),b=candidate.field(tag);
            if(previous.id==old_master.id){
                if(tag==frames_tag){
                    const auto old_frames=read_frames(previous),new_frames=read_frames(candidate);
                    const std::array<std::pair<unsigned,unsigned>,6> allowed{{{14,2},{18,2},{32,2},{34,2},{36,2},{38,2}}};
                    for(const auto& frame:new_frames)equal_except(old_frames.front().header,frame.header,allowed);
                    continue;
                }
                if(tag==master_startup){
                    const std::array<std::pair<unsigned,unsigned>,4> allowed{{{14,2},{0x3a,2},{50,4},{70,4}}};equal_except(a,b,allowed);
                    require(((word(a,50)^word(b,50))&~0x4008U)==0,"unrelated native master feature flags changed");continue;
                }
                if(tag==master_diagnostics){const std::array<std::pair<unsigned,unsigned>,1> allowed{{{14,2}}};equal_except(a,b,allowed);continue;}
                if(tag==master_units){require(a.size()>=20&&b.size()>=20&&std::equal(a.begin(),a.begin()+10,b.begin())&&std::equal(a.end()-8,a.end()-2,b.end()-8),"master SyncUnit identity changed");continue;}
                if(tag==device_info){require(a.size()>=24&&b.size()>=24&&word(a,20)==word(b,20),"master device identity changed");const auto end=24+word(a,20)+2+word(a,24+word(a,20)+2,2);require(end<=a.size()&&end<=b.size(),"invalid virtual coupler registry");const std::array<std::pair<unsigned,unsigned>,2> allowed{{{0,4},{10,2}}};equal_except(a.first(end),b.first(end),allowed);continue;}
            }
            if(previous.id==old_sync.id&&(tag==sync_members||tag==sync_offsets||tag==sync_size||tag==sync_wkc))continue;
            if(previous.id==info_id&&tag==image_size){const std::array<std::pair<unsigned,unsigned>,3> allowed{{{0,4},{20,4},{24,4}}};equal_except(a,b,allowed);continue;}
            if(previous.id==process_id&&tag==image_size){const std::array<std::pair<unsigned,unsigned>,1> allowed{{{0,8}}};equal_except(a,b,allowed);continue;}
            if(previous.type==0x01020060&&(tag==input_copies||tag==output_copies||tag==copy_names))continue;
            require(a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin()),"native topology changed an unrelated parameter");
        }
    }
    for(const auto& item:before.objects)if(!old_slaves.contains(item.id))by_id(after.objects,item.id);
    validate_topology(after,new_master,new_sync);
    // Strip only the native create commands; every other boot instruction and
    // all system/network/task XML must retain its meaning and ordering.
    for(auto* project:{&before,&after})for(const auto& [id,node]:project->nodes)project->commands->DeleteChild(node);
    require(canonical(before.document.RootElement())==canonical(after.document.RootElement()),"native topology changed boot commands or system metadata");
}
}
