//
// Created by Administrator on 2026/12/6.
//

#ifndef PICTOR_ENGINE_HPP
#define PICTOR_ENGINE_HPP

namespace pictor {
struct EngineConfig final {

};

struct EngineContext {

};
class Engine {
public:
    static Engine& self() noexcept {
        static Engine Pictor;
        return Pictor;
    }

    Engine(Engine const&) = delete;
    Engine(Engine &&) = delete;
    Engine operator=(Engine const&) = delete;
    Engine operator=(Engine &&) = delete;
private:
    Engine() = default;
};

}


#endif //PICTOR_ENGINE_HPP
