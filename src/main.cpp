#include <iostream>
#include <fstream>
#include <ctime>
#include <string>
#include <cstring>
#include <cstdint>
#include <exception>
#include <limits>
#include <algorithm>
#include "ssd/SSD_Defs.h"
#include "exec/Execution_Parameter_Set.h"
#include "exec/SSD_Device.h"
#include "exec/Host_System.h"
#include "utils/rapidxml/rapidxml.hpp"
#include "utils/DistributionTypes.h"
#include "ssd/FTL.h"

using namespace std;


void command_line_args(char* argv[], string& input_file_path, string& workload_file_path)
{

	for (int arg_cntr = 1; arg_cntr < 5; arg_cntr++) {
		string arg = argv[arg_cntr];

		char file_path_switch[] = "-i";
		if (arg.compare(0, strlen(file_path_switch), file_path_switch) == 0) {
			input_file_path.assign(argv[++arg_cntr]);
			//cout << input_file_path << endl;
			continue;
		}

		char workload_path_switch[] = "-w";
		if (arg.compare(0, strlen(workload_path_switch), workload_path_switch) == 0) {
			workload_file_path.assign(argv[++arg_cntr]);
			//cout << workload_file_path << endl;
			continue;
		}
	}
}

void read_configuration_parameters(const string ssd_config_file_path, Execution_Parameter_Set* exec_params)
{
	ifstream ssd_config_file;
	ssd_config_file.open(ssd_config_file_path.c_str());

	if (!ssd_config_file) {
		PRINT_MESSAGE("The specified SSD configuration file does not exist.")
		PRINT_MESSAGE("Using MQSim's default configuration.")
		PRINT_MESSAGE("Writing the default configuration parameters to the expected configuration file.")

		Utils::XmlWriter xmlwriter;
		string tmp;
		xmlwriter.Open(ssd_config_file_path.c_str());
		exec_params->XML_serialize(xmlwriter);
		xmlwriter.Close();
		PRINT_MESSAGE("[====================] Done!\n")
	} else {
		//Read input workload parameters
		string line((std::istreambuf_iterator<char>(ssd_config_file)),
			std::istreambuf_iterator<char>());
		ssd_config_file >> line;
		if (line.compare("USE_INTERNAL_PARAMS") != 0) {
			rapidxml::xml_document<> doc;    // character type defaults to char
			char* temp_string = new char[line.length() + 1];
			strcpy(temp_string, line.c_str());
			doc.parse<0>(temp_string);
			rapidxml::xml_node<> *mqsim_config = doc.first_node("Execution_Parameter_Set");
			if (mqsim_config != NULL) {
				exec_params = new Execution_Parameter_Set;
				exec_params->XML_deserialize(mqsim_config);
			} else {
				PRINT_MESSAGE("Error in the SSD configuration file!")
				PRINT_MESSAGE("Using MQSim's default configuration.")
			}
		} else {
			PRINT_MESSAGE("Using MQSim's default configuration.");
			PRINT_MESSAGE("Writing the default configuration parameters to the expected configuration file.");

			Utils::XmlWriter xmlwriter;
			string tmp;
			xmlwriter.Open(ssd_config_file_path.c_str());
			exec_params->XML_serialize(xmlwriter);
			xmlwriter.Close();
			PRINT_MESSAGE("[====================] Done!\n")
		}
	}

	ssd_config_file.close();
}

std::vector<std::vector<IO_Flow_Parameter_Set*>*>* read_workload_definitions(const string workload_defs_file_path)
{
	std::vector<std::vector<IO_Flow_Parameter_Set*>*>* io_scenarios = new std::vector<std::vector<IO_Flow_Parameter_Set*>*>;

	ifstream workload_defs_file;
	workload_defs_file.open(workload_defs_file_path.c_str());
	bool use_default_workloads = true;
	if (!workload_defs_file) {
		PRINT_MESSAGE("The specified workload definition file does not exist!");
		PRINT_MESSAGE("Using MQSim's default workload definitions.");
		PRINT_MESSAGE("Writing the default workload definitions to the expected workload definition file.");
		PRINT_MESSAGE("[====================] Done!\n");
	} else {
		string line((std::istreambuf_iterator<char>(workload_defs_file)), std::istreambuf_iterator<char>());
		if (line.compare("USE_INTERNAL_PARAMS") != 0) {
			rapidxml::xml_document<> doc;
			// character type defaults to char
			char* temp_string = new char[line.length() + 1];
			strcpy(temp_string, line.c_str());
			doc.parse<0>(temp_string);
			rapidxml::xml_node<> *mqsim_io_scenarios = doc.first_node("MQSim_IO_Scenarios");
			if (mqsim_io_scenarios != NULL) {
				for (auto xml_io_scenario = mqsim_io_scenarios->first_node("IO_Scenario"); xml_io_scenario; xml_io_scenario = xml_io_scenario->next_sibling("IO_Scenario")) {
					std::vector<IO_Flow_Parameter_Set*>* scenario_definition = new std::vector<IO_Flow_Parameter_Set*>;
					for (auto flow_def = xml_io_scenario->first_node(); flow_def; flow_def = flow_def->next_sibling()) {
						IO_Flow_Parameter_Set* flow;
						if (strcmp(flow_def->name(), "IO_Flow_Parameter_Set_Synthetic") == 0) {
							flow = new IO_Flow_Parameter_Set_Synthetic;
							((IO_Flow_Parameter_Set_Synthetic*)flow)->XML_deserialize(flow_def);
						} else if (strcmp(flow_def->name(), "IO_Flow_Parameter_Set_Trace_Based") == 0) {
							flow = new IO_Flow_Parameter_Set_Trace_Based;
							((IO_Flow_Parameter_Set_Trace_Based*)flow)->XML_deserialize(flow_def);
						}
						scenario_definition->push_back(flow);
					}
					io_scenarios->push_back(scenario_definition);
					use_default_workloads = false;
				}
			} else {
				PRINT_MESSAGE("Error in the workload definition file!");
				PRINT_MESSAGE("Using MQSim's default workload definitions.");
				PRINT_MESSAGE("Writing the default workload definitions to the expected workload definition file.");
				PRINT_MESSAGE("[====================] Done!\n");
			}
		}
	}

	if (use_default_workloads) {
		std::vector<IO_Flow_Parameter_Set*>* scenario_definition = new std::vector<IO_Flow_Parameter_Set*>;
		IO_Flow_Parameter_Set_Synthetic* io_flow_1 = new IO_Flow_Parameter_Set_Synthetic;
		io_flow_1->Device_Level_Data_Caching_Mode = SSD_Components::Caching_Mode::WRITE_CACHE;
		io_flow_1->Type = Flow_Type::SYNTHETIC;
		io_flow_1->Priority_Class = IO_Flow_Priority_Class::HIGH;
		io_flow_1->Channel_No = 8;
		io_flow_1->Channel_IDs = new flash_channel_ID_type[8];
		io_flow_1->Channel_IDs[0] = 0; io_flow_1->Channel_IDs[1] = 1; io_flow_1->Channel_IDs[2] = 2; io_flow_1->Channel_IDs[3] = 3;
		io_flow_1->Channel_IDs[4] = 4; io_flow_1->Channel_IDs[5] = 5; io_flow_1->Channel_IDs[6] = 6; io_flow_1->Channel_IDs[7] = 7;
		io_flow_1->Chip_No = 4;
		io_flow_1->Chip_IDs = new flash_chip_ID_type[4];
		io_flow_1->Chip_IDs[0] = 0; io_flow_1->Chip_IDs[1] = 1; io_flow_1->Chip_IDs[2] = 2; io_flow_1->Chip_IDs[3] = 3;
		io_flow_1->Die_No = 2;
		io_flow_1->Die_IDs = new flash_die_ID_type[2];
		io_flow_1->Die_IDs[0] = 0; io_flow_1->Die_IDs[1] = 1;
		io_flow_1->Plane_No = 2;
		io_flow_1->Plane_IDs = new flash_plane_ID_type[2];
		io_flow_1->Plane_IDs[0] = 0; io_flow_1->Plane_IDs[1] = 1;
		io_flow_1->Initial_Occupancy_Percentage = 50;
		io_flow_1->Working_Set_Percentage = 85;
		io_flow_1->Synthetic_Generator_Type = Utils::Request_Generator_Type::QUEUE_DEPTH;
		io_flow_1->Read_Percentage = 100;
		io_flow_1->Address_Distribution = Utils::Address_Distribution_Type::RANDOM_UNIFORM;
		io_flow_1->Percentage_of_Hot_Region = 0;
		io_flow_1->Generated_Aligned_Addresses = true;
		io_flow_1->Address_Alignment_Unit = 16;
		io_flow_1->Request_Size_Distribution = Utils::Request_Size_Distribution_Type::FIXED;
		io_flow_1->Average_Request_Size = 8;
		io_flow_1->Variance_Request_Size = 0;
		io_flow_1->Seed = 12344;
		io_flow_1->Average_No_of_Reqs_in_Queue = 2;
		io_flow_1->Bandwidth = 262144;
		io_flow_1->Stop_Time = 1000000000;
		io_flow_1->Total_Requests_To_Generate = 0;
		scenario_definition->push_back(io_flow_1);

		IO_Flow_Parameter_Set_Synthetic* io_flow_2 = new IO_Flow_Parameter_Set_Synthetic;
		io_flow_2->Device_Level_Data_Caching_Mode = SSD_Components::Caching_Mode::WRITE_CACHE;
		io_flow_2->Type = Flow_Type::SYNTHETIC;
		io_flow_2->Priority_Class = IO_Flow_Priority_Class::HIGH;
		io_flow_2->Channel_No = 8;
		io_flow_2->Channel_IDs = new flash_channel_ID_type[8];
		io_flow_2->Channel_IDs[0] = 0; io_flow_2->Channel_IDs[1] = 1; io_flow_2->Channel_IDs[2] = 2; io_flow_2->Channel_IDs[3] = 3;
		io_flow_2->Channel_IDs[4] = 4; io_flow_2->Channel_IDs[5] = 5; io_flow_2->Channel_IDs[6] = 6; io_flow_2->Channel_IDs[7] = 7;
		io_flow_2->Chip_No = 4;
		io_flow_2->Chip_IDs = new flash_chip_ID_type[4];
		io_flow_2->Chip_IDs[0] = 0; io_flow_2->Chip_IDs[1] = 1; io_flow_2->Chip_IDs[2] = 2; io_flow_2->Chip_IDs[3] = 3;
		io_flow_2->Die_No = 2;
		io_flow_2->Die_IDs = new flash_die_ID_type[2];
		io_flow_2->Die_IDs[0] = 0; io_flow_2->Die_IDs[1] = 1;
		io_flow_2->Plane_No = 2;
		io_flow_2->Plane_IDs = new flash_plane_ID_type[2];
		io_flow_2->Plane_IDs[0] = 0; io_flow_2->Plane_IDs[1] = 1;
		io_flow_2->Initial_Occupancy_Percentage = 50;
		io_flow_2->Working_Set_Percentage = 85;
		io_flow_2->Synthetic_Generator_Type = Utils::Request_Generator_Type::QUEUE_DEPTH;
		io_flow_2->Read_Percentage = 100;
		io_flow_2->Address_Distribution = Utils::Address_Distribution_Type::RANDOM_UNIFORM;
		io_flow_2->Percentage_of_Hot_Region = 0;
		io_flow_2->Generated_Aligned_Addresses = true;
		io_flow_2->Address_Alignment_Unit = 16;
		io_flow_2->Request_Size_Distribution = Utils::Request_Size_Distribution_Type::FIXED;
		io_flow_2->Average_Request_Size = 8;
		io_flow_2->Variance_Request_Size = 0;
		io_flow_2->Seed = 6533;
		io_flow_2->Average_No_of_Reqs_in_Queue = 2;
		io_flow_2->Bandwidth = 131072;
		io_flow_2->Stop_Time = 1000000000;
		io_flow_2->Total_Requests_To_Generate = 0;
		scenario_definition->push_back(io_flow_2);

		io_scenarios->push_back(scenario_definition);

		PRINT_MESSAGE("Writing default workload parameters to the expected input file.")

		Utils::XmlWriter xmlwriter;
		string tmp;
		xmlwriter.Open(workload_defs_file_path.c_str());
		tmp = "MQSim_IO_Scenarios";
		xmlwriter.Write_open_tag(tmp);
		tmp = "IO_Scenario";
		xmlwriter.Write_open_tag(tmp);

		io_flow_1->XML_serialize(xmlwriter);
		io_flow_2->XML_serialize(xmlwriter);

		xmlwriter.Write_close_tag();
		xmlwriter.Write_close_tag();
		xmlwriter.Close();
	}
	workload_defs_file.close();

	return io_scenarios;
}

struct Simulation_Completion_Status
{
	bool Generation_complete = true;
	bool Host_requests_complete = true;
	bool Events_remain = false;
	bool Explicitly_stopped = false;
	bool No_progress_detected = false;
	std::uint64_t No_progress_event_limit = 0;
	std::uint64_t Events_without_progress = 0;
	std::uint64_t Outstanding_host_requests = 0;
	std::uint64_t Deferred_allocations = 0;
	SSD_Components::Pending_Physical_Work Physical;
	SSD_Components::Endpoint_Pending_Work Pending;
	bool Drain_required = true, Drain_requested = false, Drain_verified = false, Endpoint_completed = false;
	bool Known_work_completed() const
	{
		return Generation_complete && Host_requests_complete && (!Events_remain || (Drain_verified && Endpoint_completed)) && !Explicitly_stopped && !No_progress_detected
			&& Deferred_allocations == 0 && Physical.Data_program_pages == 0
			&& Physical.Mapping_program_pages == 0 && Physical.Erase_blocks == 0 && Pending.Reads == 0
			&& Pending.Scheduler_transactions == 0 && Pending.Cache.DRAM_transfers == 0 && Pending.Cache.Waiting_requests == 0
			&& Pending.Cache.Backpressure_sectors == 0 && Pending.Cache.Writeback_pages == 0 && Pending.Mapping.Reserved_entries == 0
			&& Pending.Mapping.Waiting_transactions == 0 && Pending.Mapping.Mapping_operations == 0 && Pending.Mapping.Barriers == 0
			&& (!Drain_required || Drain_verified);
	}
};

Simulation_Completion_Status get_completion_status(SSD_Device& ssd, Host_System& host, bool drain_required)
{
	Simulation_Completion_Status status;
	status.Events_remain = Simulator->Has_pending_events();
	status.No_progress_detected = Simulator->No_progress_detected();
	status.Endpoint_completed = Simulator->Completion_reached();
	status.Explicitly_stopped = Simulator->Was_stopped() && !status.No_progress_detected && !status.Endpoint_completed;
	status.No_progress_event_limit = Simulator->Get_no_progress_event_limit();
	status.Events_without_progress = Simulator->Get_events_without_progress();
	for (const auto flow : host.Get_io_flows()) {
		status.Generation_complete = status.Generation_complete && flow->Has_finished_generating();
		const std::uint64_t generated = flow->Get_generated_request_count();
		const std::uint64_t serviced = flow->Get_serviced_request_count();
		status.Host_requests_complete = status.Host_requests_complete && generated == serviced;
		if (generated > serviced) status.Outstanding_host_requests += generated - serviced;
	}
	auto ftl = static_cast<SSD_Components::FTL*>(ssd.Firmware);
	status.Drain_required = drain_required;
	status.Drain_requested = ftl->Measurement_drain_requested();
	status.Drain_verified = ftl->Measurement_drain_verified();
	status.Pending = ftl->Get_endpoint_pending_work();
	status.Deferred_allocations = ftl->Address_Mapping_Unit->Get_pending_capacity_transaction_count();
	status.Physical = ftl->BlockManager->Get_pending_physical_work();
	return status;
}

void collect_results(SSD_Device& ssd, Host_System& host, const char* output_file_path, const Simulation_Completion_Status& status)
{
	Utils::XmlWriter xmlwriter;
	xmlwriter.Open(output_file_path);

	std::string tmp("MQSim_Results");
	xmlwriter.Write_open_tag(tmp);
	xmlwriter.Write_start_element_tag("Simulation_Completion");
	xmlwriter.Write_attribute_string_inline("Known_Work_Completed", status.Known_work_completed() ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("Host_Generation_Complete", status.Generation_complete ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("Host_Requests_Complete", status.Host_requests_complete ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("Outstanding_Host_Requests", std::to_string(status.Outstanding_host_requests));
	xmlwriter.Write_attribute_string_inline("Deferred_Data_Allocation_Transactions", std::to_string(status.Deferred_allocations));
	xmlwriter.Write_attribute_string_inline("Pending_Data_Programs", std::to_string(status.Physical.Data_program_pages));
	xmlwriter.Write_attribute_string_inline("Pending_Mapping_Programs", std::to_string(status.Physical.Mapping_program_pages));
	xmlwriter.Write_attribute_string_inline("Pending_GC_WL_Erases", std::to_string(status.Physical.Erase_blocks));
	xmlwriter.Write_attribute_string_inline("Events_Remain", status.Events_remain ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("Explicitly_Stopped", status.Explicitly_stopped ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("No_Progress_Detected", status.No_progress_detected ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("No_Progress_Event_Limit", std::to_string(status.No_progress_event_limit));
	xmlwriter.Write_attribute_string_inline("Events_Without_Progress", std::to_string(status.Events_without_progress));
	xmlwriter.Write_attribute_string_inline("Measurement_Endpoint", status.Drain_required ? "drained" : "snapshot");
	xmlwriter.Write_attribute_string_inline("Drain_Requested", status.Drain_requested ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("Drain_Verified", status.Drain_verified ? "true" : "false");
	xmlwriter.Write_attribute_string_inline("Dirty_Data_Cache_Pages", std::to_string(status.Pending.Cache.Dirty_pages));
	xmlwriter.Write_attribute_string_inline("Dirty_CMT_Entries", std::to_string(status.Pending.Mapping.Dirty_entries));
	xmlwriter.Write_attribute_string_inline("Pending_Read_Pages", std::to_string(status.Pending.Reads));
	xmlwriter.Write_attribute_string_inline("Pending_Scheduler_Transactions", std::to_string(status.Pending.Scheduler_transactions));
	xmlwriter.Write_end_element_tag();
	
	host.Report_results_in_XML("", xmlwriter);
	ssd.Report_results_in_XML("", xmlwriter);

	xmlwriter.Write_close_tag();

	std::vector<Host_Components::IO_Flow_Base*> IO_flows = host.Get_io_flows();
	for (unsigned int stream_id = 0; stream_id < IO_flows.size(); stream_id++) {
		cout << "Flow " << IO_flows[stream_id]->ID() << " - total requests generated: " << IO_flows[stream_id]->Get_generated_request_count()
			<< " total requests serviced:" << IO_flows[stream_id]->Get_serviced_request_count() << endl;
		cout << "                   - device response time: " << IO_flows[stream_id]->Get_device_response_time() << " (us)"
			<< " end-to-end request delay:" << IO_flows[stream_id]->Get_end_to_end_request_delay() << " (us)" << endl;
	}
}

void print_help()
{
	cout << "MQSim - SSD simulator with both NVMe and SATA host interface behavior, see ReadMe.md for details" << endl <<
		"Standalone Usage:" << endl <<
		"./MQSim -i config.xml -w workload.xml [--measurement-endpoint drained|snapshot] [--no-progress-event-limit N]" << endl <<
		"The default drained endpoint flushes data and mapping caches after finite host work completes." << endl <<
		"N counts callbacks without useful progress while known work is pending; 0 disables the guard." << endl;
}

std::uint64_t parse_progress_event_limit(const char* text)
{
	if (text == NULL || *text == '\0') throw std::invalid_argument("Progress event limit must contain decimal digits");
	std::uint64_t limit = 0;
	for (const char* cursor = text; *cursor; ++cursor) {
		if (*cursor < '0' || *cursor > '9') throw std::invalid_argument("Progress event limit must contain decimal digits only");
		const std::uint64_t digit = *cursor - '0';
		if (limit > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
			throw std::out_of_range("Progress event limit exceeds uint64 range");
		limit = limit * 10 + digit;
	}
	return limit;
}

int run_simulations(int argc, char* argv[])
{
	string ssd_config_file_path, workload_defs_file_path;
	if (argc < 5 || (argc - 5) % 2 != 0) {
		// MQSim expects 2 arguments: 1) the path to the SSD configuration definition file, and 2) the path to the workload definition file
		print_help();
		return 1;
	}

	command_line_args(argv, ssd_config_file_path, workload_defs_file_path);
	bool progress_limit_overridden = false, endpoint_overridden = false, drain_required = true;
	std::uint64_t requested_progress_limit = 0;
	for (int index = 5; index < argc; index += 2) {
		const std::string option(argv[index]);
		if (option == "--no-progress-event-limit" && !progress_limit_overridden) {
			progress_limit_overridden = true;
			requested_progress_limit = parse_progress_event_limit(argv[index + 1]);
		} else if (option == "--measurement-endpoint" && !endpoint_overridden) {
			endpoint_overridden = true;
			const std::string value(argv[index + 1]);
			if (value != "drained" && value != "snapshot") throw std::invalid_argument("Measurement endpoint must be drained or snapshot");
			drain_required = value == "drained";
		} else throw std::invalid_argument("Unknown or duplicate standalone option: " + option);
	}

	Execution_Parameter_Set* exec_params = new Execution_Parameter_Set;
	read_configuration_parameters(ssd_config_file_path, exec_params);
	std::vector<std::vector<IO_Flow_Parameter_Set*>*>* io_scenarios = read_workload_definitions(workload_defs_file_path);

	int cntr = 1;
	int exit_code = 0;
	for (auto io_scen = io_scenarios->begin(); io_scen != io_scenarios->end(); io_scen++, cntr++) {
		time_t start_time = time(0);
		char* dt = ctime(&start_time);
		PRINT_MESSAGE("MQSim started at " << dt)
		PRINT_MESSAGE("******************************")
		PRINT_MESSAGE("Executing scenario " << cntr << " out of " << io_scenarios->size() << " .......")

		//The simulator should always be reset, before starting the actual simulation
		Simulator->Reset();

		exec_params->Host_Configuration.IO_Flow_Definitions.clear();
		for (auto io_flow_def = (*io_scen)->begin(); io_flow_def != (*io_scen)->end(); io_flow_def++) {
			exec_params->Host_Configuration.IO_Flow_Definitions.push_back(*io_flow_def);
		}

		SSD_Device ssd(&exec_params->SSD_Device_Configuration, &exec_params->Host_Configuration.IO_Flow_Definitions);//Create SSD_Device based on the specified parameters
		exec_params->Host_Configuration.Input_file_path = workload_defs_file_path.substr(0, workload_defs_file_path.find_last_of("."));//Create Host_System based on the specified parameters
		Host_System host(&exec_params->Host_Configuration, exec_params->SSD_Device_Configuration.Enabled_Preconditioning, ssd.Host_interface);
		host.Attach_ssd_device(&ssd);
		auto ftl = static_cast<SSD_Components::FTL*>(ssd.Firmware);
		if (drain_required) {
			for (const auto flow : host.Get_io_flows())
				if (!flow->Has_finite_workload()) throw std::invalid_argument("Drained measurement requires a finite request count, stop time, or trace");
			Simulator->Set_completion_handler([&host, ftl]() {
				for (const auto flow : host.Get_io_flows())
					if (!flow->Has_finished_generating() || flow->Get_generated_request_count() != flow->Get_serviced_request_count()) return false;
				return ftl->Advance_measurement_drain();
			});
		}
		std::uint64_t progress_limit = 0;
		if (drain_required || ftl->Is_temperature_aware_placement_enabled()) {
			progress_limit = std::max<std::uint64_t>(10000000,
				static_cast<std::uint64_t>(ftl->Address_Mapping_Unit->Get_device_physical_pages_count()) * 1024);
		}
		if (progress_limit_overridden) progress_limit = requested_progress_limit;
		if (progress_limit != 0) {
			const auto progress_flows = host.Get_io_flows();
			Simulator->Set_progress_watchdog([progress_flows, ftl]() {
				std::uint64_t token = 0;
				bool work_pending = false;
				for (const auto flow : progress_flows) {
					token += flow->Get_serviced_request_count();
					work_pending = work_pending || flow->Get_generated_request_count() != flow->Get_serviced_request_count();
				}
				const auto& counters = ftl->Get_runtime_accounting();
				token += counters.User_data_programs.Pages + counters.GC_mapping_victims.Reclaimed_invalid_pages;
				for (const auto& victim : counters.GC_data_victims) token += victim.Reclaimed_invalid_pages;
				if (ftl->Measurement_drain_requested()) token += counters.Mapping_programs.Pages - counters.Relocation_mapping_programs.Pages;
				work_pending = work_pending || ftl->BlockManager->Get_pending_program_page_count() != 0
					|| ftl->BlockManager->Has_ongoing_gc_operations()
					|| ftl->Address_Mapping_Unit->Get_pending_capacity_transaction_count() != 0;
				return MQSimEngine::Progress_Sample{token, work_pending};
			}, progress_limit);
		}

		Simulator->Start_simulation();
		const auto completion = get_completion_status(ssd, host, drain_required);
		if (!completion.Known_work_completed()) {
			exit_code = 2;
			if (completion.No_progress_detected) {
				std::cerr << "ERROR: No useful progress for " << completion.Events_without_progress
					<< " callbacks while work remained pending; progress guard stopped the run." << std::endl;
			}
			std::cerr << "ERROR: Scenario " << cntr << " ended with incomplete work: host generation complete="
				<< completion.Generation_complete << ", outstanding host requests=" << completion.Outstanding_host_requests
				<< ", deferred allocations=" << completion.Deferred_allocations
				<< ", pending data/mapping programs=" << completion.Physical.Data_program_pages << "/"
				<< completion.Physical.Mapping_program_pages << ", pending erases=" << completion.Physical.Erase_blocks
				<< ", dirty data/CMT entries=" << completion.Pending.Cache.Dirty_pages << "/" << completion.Pending.Mapping.Dirty_entries
				<< ", drain required/verified=" << completion.Drain_required << "/" << completion.Drain_verified << std::endl;
		}

		time_t end_time = time(0);
		dt = ctime(&end_time);
		PRINT_MESSAGE("MQSim finished at " << dt)
		uint64_t duration = (uint64_t)difftime(end_time, start_time);
		PRINT_MESSAGE("Total simulation time: " << duration / 3600 << ":" << (duration % 3600) / 60 << ":" << ((duration % 3600) % 60))
		PRINT_MESSAGE("");

		PRINT_MESSAGE("Writing results to output file .......");
		collect_results(ssd, host, (workload_defs_file_path.substr(0, workload_defs_file_path.find_last_of(".")) + "_scenario_" + std::to_string(cntr) + ".xml").c_str(), completion);
	}
	if (exit_code != 0) {
		std::cerr << "Simulation ended with incomplete work; partial results were written." << std::endl;
		return exit_code;
	}
    cout << "Simulation complete; Press any key to exit." << endl;

	cin.get(); // Disable if you prefer batch runs

	return 0;
}

int main(int argc, char* argv[])
{
	try {
		return run_simulations(argc, argv);
	} catch (const std::exception& error) {
		std::cerr << "ERROR: " << error.what() << std::endl;
		return 1;
	}
}
