#ifndef ENGINE_H
#define ENGINE_H

#include <iostream>
#include <unordered_map>
#include <cstdint>
#include <functional>
#include "Sim_Defs.h"
#include "EventTree.h"
#include "Sim_Object.h"

namespace MQSimEngine {
	struct Progress_Sample
	{
		std::uint64_t Token;
		bool Work_pending;
	};
	class Engine
	{
		friend class EventTree;
	public:
		Engine()
		{
			this->_EventList = new EventTree;
			stop = false;
			started = false;
			_sim_time = 0;
		}

		~Engine() {
			delete _EventList;
		}
		
		static Engine* Instance();
		sim_time_type Time();
		Sim_Event* Register_sim_event(sim_time_type fireTime, Sim_Object* targetObject, void* parameters = NULL, int type = 0);
		void Ignore_sim_event(Sim_Event*);
		void Reset();
		void AddObject(Sim_Object* obj);
		Sim_Object* GetObject(sim_object_id_type object_id);
		void RemoveObject(Sim_Object* obj);
		void Start_simulation();
		void Stop_simulation();
		bool Has_started();
		bool Has_pending_events() const { return _EventList->Count != 0; }
		bool Was_stopped() const { return stop; }
		void Set_completion_handler(std::function<bool()> handler) { completion_handler = std::move(handler); completion_reached = false; }
		bool Completion_reached() const { return completion_reached; }
		// Zero disables the guard. The sampler describes application progress,
		// so generic event execution is never mistaken for useful work.
		void Set_progress_watchdog(std::function<Progress_Sample()> sampler, std::uint64_t event_limit);
		bool No_progress_detected() const { return no_progress_detected; }
		std::uint64_t Get_no_progress_event_limit() const { return no_progress_event_limit; }
		std::uint64_t Get_events_without_progress() const { return events_without_progress; }
		bool Is_integrated_execution_mode();
	private:
		sim_time_type _sim_time;
		EventTree* _EventList;
		std::unordered_map<sim_object_id_type, Sim_Object*> _ObjectList;
		bool stop;
		bool started;
		std::function<bool()> completion_handler;
		bool completion_reached = false;
		void Check_completion();
		std::function<Progress_Sample()> progress_sampler;
		std::uint64_t no_progress_event_limit = 0;
		std::uint64_t events_without_progress = 0;
		std::uint64_t last_progress_token = 0;
		bool no_progress_detected = false;
		void Check_execution_progress();
		static Engine* _instance;
	};
}

#define Simulator MQSimEngine::Engine::Instance()
#endif // !ENGINE_H
