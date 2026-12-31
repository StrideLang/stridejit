#include "stride/testing/functiontestrunner.hpp"
#include "stride/testing/memorytracker.hpp"
#include <algorithm>
#include <cmath>
#include <sstream>
#include <iostream>

namespace strd::test {

namespace {

inline void invokeProcessFunction(void* fnPtr, const std::vector<void*>& args) {
    if (!fnPtr) return;

    switch (args.size()) {
        case 0: {
            auto fn = reinterpret_cast<void(*)()>(fnPtr);
            fn();
            break;
        }
        case 1: {
            auto fn = reinterpret_cast<void(*)(void*)>(fnPtr);
            fn(args[0]);
            break;
        }
        case 2: {
            auto fn = reinterpret_cast<void(*)(void*, void*)>(fnPtr);
            fn(args[0], args[1]);
            break;
        }
        case 3: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2]);
            break;
        }
        case 4: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3]);
            break;
        }
        case 5: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4]);
            break;
        }
        case 6: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5]);
            break;
        }
        case 7: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6]);
            break;
        }
        case 8: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7]);
            break;
        }
        case 9: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8]);
            break;
        }
        case 10: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9]);
            break;
        }
        case 11: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9], args[10]);
            break;
        }
        case 12: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9], args[10], args[11]);
            break;
        }
        case 13: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9], args[10], args[11], args[12]);
            break;
        }
        case 14: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9], args[10], args[11], args[12], args[13]);
            break;
        }
        case 15: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9], args[10], args[11], args[12], args[13], args[14]);
            break;
        }
        case 16: {
            auto fn = reinterpret_cast<void(*)(void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*, void*)>(fnPtr);
            fn(args[0], args[1], args[2], args[3], args[4], args[5], args[6], args[7], args[8], args[9], args[10], args[11], args[12], args[13], args[14], args[15]);
            break;
        }
        default:
            std::cerr << "Warning: invokeProcessFunction called with unsupported argument count: " << args.size() << std::endl;
            break;
    }
}

} // namespace

FunctionTestRunner::FunctionTestRunner(const std::string& sharedLibPath)
    : m_loader(std::make_unique<DynamicLoader>(sharedLibPath)) {}

FunctionTestRunner::FunctionTestRunner(void* functionPointer)
    : m_directFunctionPointer(functionPointer) {
    if (!m_directFunctionPointer) {
        m_directErrorMsg = "FunctionTestRunner initialized with null function pointer.";
    }
}

bool FunctionTestRunner::isLoaded() const {
    if (m_loader) {
        return m_loader->isLoaded();
    }
    return m_directFunctionPointer != nullptr;
}

const std::string& FunctionTestRunner::getErrorMessage() const {
    if (m_loader) {
        return m_loader->getErrorMessage();
    }
    return m_directErrorMsg;
}

TestRunResult FunctionTestRunner::runTest(const FunctionTestSpec& spec) {
    void* processFn = nullptr;
    if (m_loader) {
        if (!m_loader->isLoaded()) {
            TestRunResult result;
            result.passed = false;
            result.errorMessage = m_loader->getErrorMessage();
            return result;
        }

        std::string procName = spec.functionName + "_process";
        processFn = m_loader->getRawSymbol(procName);
        std::string targetName = procName;
        if (!processFn) {
            processFn = m_loader->getRawSymbol(spec.functionName);
            targetName = spec.functionName;
        }

        if (!processFn) {
            TestRunResult result;
            result.passed = false;
            result.errorMessage = "Could not resolve process symbol: '" + procName + "' in shared library.";
            return result;
        }

        void* invokerFn = m_loader->getRawSymbol(targetName + "_invoker");
        if (!invokerFn) {
            invokerFn = m_loader->getRawSymbol(spec.functionName + "_invoker");
        }
        if (invokerFn) {
            m_invokerPointer = invokerFn;
        }
    } else {
        processFn = m_directFunctionPointer;
    }

    return runTestWithFunction(spec, processFn);
}

TestRunResult FunctionTestRunner::runTestWithFunction(const FunctionTestSpec& spec, void* processFn) {
    TestRunResult result;
    if (!processFn && !m_invokerPointer) {
        result.passed = false;
        result.errorMessage = "Process function pointer is null.";
        return result;
    }

    auto toDoubleVal = [](const SignalScalarValue& v) -> double {
        return std::visit([](auto&& arg) -> double {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, bool>) return arg ? 1.0 : 0.0;
            else return static_cast<double>(arg);
        }, v);
    };

    auto toInt32Val = [](const SignalScalarValue& v) -> int32_t {
        return std::visit([](auto&& arg) -> int32_t {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, bool>) return arg ? 1 : 0;
            else return static_cast<int32_t>(arg);
        }, v);
    };

    auto toBoolVal = [](const SignalScalarValue& v) -> bool {
        return std::visit([](auto&& arg) -> bool {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, bool>) return arg;
            else return arg != 0;
        }, v);
    };

    if (m_argInfos.empty()) {
        result.passed = false;
        result.errorMessage = "FunctionTestRunner: function argument metadata (m_argInfos) must be provided.";
        return result;
    }
        struct ArgBuffer {
            std::vector<double> doubleVec;
            std::vector<int32_t> int32Vec;
            std::vector<uint8_t> boolVec;
            double scalarDouble{0.0};
            int32_t scalarInt32{0};
            uint8_t scalarBool{0};
        };

        std::vector<ArgBuffer> argBuffers(m_argInfos.size());
        std::vector<void*> argPtrs(m_argInfos.size(), nullptr);

        auto populateArgsForTick = [&](size_t t) {
            for (size_t i = 0; i < m_argInfos.size(); ++i) {
                const auto& info = m_argInfos[i];
                if (info.role == FunctionArgInfo::Role::State) {
                    argPtrs[i] = m_statePtr;
                } else if (info.role == FunctionArgInfo::Role::MemberAccess) {
                    if (!argPtrs[i]) {
                        if (info.type == DataType::INT32) {
                            argBuffers[i].scalarInt32 = info.propertyValue;
                            argPtrs[i] = &argBuffers[i].scalarInt32;
                        } else {
                            argBuffers[i].scalarDouble = static_cast<double>(info.propertyValue);
                            argPtrs[i] = &argBuffers[i].scalarDouble;
                        }
                    }
                }
            }

            for (size_t i = 0; i < m_argInfos.size(); ++i) {
                const auto& info = m_argInfos[i];
                if (info.role == FunctionArgInfo::Role::State ||
                    info.role == FunctionArgInfo::Role::MemberAccess) {
                    continue;
                }

                const SignalStreamVector* prepStream = nullptr;
                for (const auto& st : spec.prepareStreams) {
                    if (st.portName == info.name || st.portName == info.name + "Port") {
                        prepStream = &st;
                        break;
                    }
                }

                const SignalStreamVector* valStream = nullptr;
                for (const auto& st : spec.validateStreams) {
                    if (st.portName == info.name || st.portName == info.name + "Port") {
                        valStream = &st;
                        break;
                    }
                }

                if (info.role == FunctionArgInfo::Role::Output ||
                    (info.role == FunctionArgInfo::Role::External && valStream != nullptr)) {
                    if (info.isArray() || (valStream && valStream->isArrayPort)) {
                        size_t arrSize = info.count > 0 ? info.count : 1;
                        if (valStream && t < valStream->tickValues.size() && !valStream->tickValues[t].empty()) {
                            arrSize = valStream->tickValues[t].size();
                        } else if (valStream && !valStream->values.empty()) {
                            arrSize = valStream->values.size();
                        }
                        if (info.type == DataType::INT32) {
                            if (argBuffers[i].int32Vec.size() != arrSize) {
                                argBuffers[i].int32Vec.assign(arrSize, 0);
                            }
                            argPtrs[i] = argBuffers[i].int32Vec.data();
                        } else if (info.type == DataType::BOOL) {
                            if (argBuffers[i].boolVec.size() != arrSize) {
                                argBuffers[i].boolVec.assign(arrSize, 0);
                            }
                            argPtrs[i] = argBuffers[i].boolVec.data();
                        } else {
                            if (argBuffers[i].doubleVec.size() != arrSize) {
                                argBuffers[i].doubleVec.assign(arrSize, 0.0);
                            }
                            argPtrs[i] = argBuffers[i].doubleVec.data();
                        }
                    } else {
                        if (info.type == DataType::INT32) {
                            argPtrs[i] = &argBuffers[i].scalarInt32;
                        } else if (info.type == DataType::BOOL) {
                            argPtrs[i] = &argBuffers[i].scalarBool;
                        } else {
                            argPtrs[i] = &argBuffers[i].scalarDouble;
                        }
                    }
                } else if (info.role == FunctionArgInfo::Role::Input ||
                           info.role == FunctionArgInfo::Role::Property ||
                           info.role == FunctionArgInfo::Role::External) {
                    bool isArr = info.isArray() || (prepStream && prepStream->isArrayPort);
                    if (isArr) {
                        std::vector<SignalScalarValue> curVals;
                        if (prepStream) {
                            if (t < prepStream->tickValues.size()) {
                                curVals = prepStream->tickValues[t];
                            } else if (t < prepStream->values.size()) {
                                curVals = prepStream->values;
                            }
                        }
                        size_t arrSize = !curVals.empty() ? curVals.size() : (info.count > 0 ? info.count : 0);
                        if (info.type == DataType::INT32) {
                            argBuffers[i].int32Vec.resize(arrSize, 0);
                            for (size_t k = 0; k < curVals.size(); ++k) {
                                argBuffers[i].int32Vec[k] = toInt32Val(curVals[k]);
                            }
                            argPtrs[i] = argBuffers[i].int32Vec.data();
                        } else if (info.type == DataType::BOOL) {
                            argBuffers[i].boolVec.resize(arrSize, 0);
                            for (size_t k = 0; k < curVals.size(); ++k) {
                                argBuffers[i].boolVec[k] = toBoolVal(curVals[k]) ? 1 : 0;
                            }
                            argPtrs[i] = argBuffers[i].boolVec.data();
                        } else {
                            argBuffers[i].doubleVec.resize(arrSize, 0.0);
                            for (size_t k = 0; k < curVals.size(); ++k) {
                                argBuffers[i].doubleVec[k] = toDoubleVal(curVals[k]);
                            }
                            argPtrs[i] = argBuffers[i].doubleVec.data();
                        }

                        if (!info.sizeProperty.empty()) {
                            for (size_t s = 0; s < m_argInfos.size(); ++s) {
                                if (m_argInfos[s].name == info.sizeProperty) {
                                    argBuffers[s].scalarInt32 = static_cast<int32_t>(arrSize);
                                    argPtrs[s] = &argBuffers[s].scalarInt32;
                                    break;
                                }
                            }
                        }
                    } else {
                        SignalScalarValue val = 0.0;
                        if (prepStream) {
                            if (t < prepStream->tickValues.size() && !prepStream->tickValues[t].empty()) {
                                val = prepStream->tickValues[t][0];
                            } else if (t < prepStream->values.size()) {
                                val = prepStream->values[t];
                            }
                        }
                        argBuffers[i].scalarDouble = toDoubleVal(val);
                        argBuffers[i].scalarInt32 = toInt32Val(val);
                        argBuffers[i].scalarBool = toBoolVal(val) ? 1 : 0;
                        if (info.type == DataType::INT32) {
                            argPtrs[i] = &argBuffers[i].scalarInt32;
                        } else if (info.type == DataType::BOOL) {
                            argPtrs[i] = &argBuffers[i].scalarBool;
                        } else {
                            argPtrs[i] = &argBuffers[i].scalarDouble;
                        }
                    }
                }
            }

            for (const auto& prepStream : spec.prepareStreams) {
                bool isArg = false;
                for (const auto& info : m_argInfos) {
                    if (info.name == prepStream.portName || info.name + "Port" == prepStream.portName) {
                        isArg = true;
                        break;
                    }
                }
                if (!m_stateAccessor.has_value() || !m_statePtr) {
                    continue;
                }
                bool inState = !isArg;
                if (isArg && !prepStream.isArrayPort && m_stateAccessor->hasVar) {
                    inState = m_stateAccessor->hasVar(m_statePtr, prepStream.portName);
                } else if (isArg && prepStream.isArrayPort && m_stateAccessor->hasArrayVar) {
                    inState = m_stateAccessor->hasArrayVar(m_statePtr, prepStream.portName);
                }
                if (inState) {
                    SignalScalarValue val = 0.0;
                    if (t < prepStream.tickValues.size() && !prepStream.tickValues[t].empty()) {
                        val = prepStream.tickValues[t][0];
                    } else if (t < prepStream.values.size()) {
                        val = prepStream.values[t];
                    }
                    if (prepStream.isArrayPort && m_stateAccessor->setArrayVar) {
                        std::vector<SignalScalarValue> curVals;
                        if (t < prepStream.tickValues.size()) {
                            curVals = prepStream.tickValues[t];
                        } else if (!prepStream.values.empty()) {
                            curVals = prepStream.values;
                        }
                        for (size_t k = 0; k < curVals.size(); ++k) {
                            m_stateAccessor->setArrayVar(m_statePtr, prepStream.portName, k, toDoubleVal(curVals[k]));
                        }
                    } else if (m_stateAccessor->setVar) {
                        m_stateAccessor->setVar(m_statePtr, prepStream.portName, toDoubleVal(val));
                    }
                }
            }
        };

        auto invokeStep = [&]() {
            if (m_invokerPointer) {
                auto invokerFn = reinterpret_cast<int32_t(*)(void**)>(m_invokerPointer);
                invokerFn(argPtrs.data());
            } else {
                invokeProcessFunction(processFn, argPtrs);
            }
        };

        struct StreamStats {
            double maxAbsError{0.0};
            double sumErrorSq{0.0};
            double sumRefSq{0.0};
            size_t sampleCount{0};
        };
        std::vector<StreamStats> streamStats(spec.validateStreams.size());

        auto readPortScalarVal = [&](const std::string& name) -> SignalScalarValue {
            for (size_t a = 0; a < m_argInfos.size(); ++a) {
                if (m_argInfos[a].name == name || m_argInfos[a].name + "Port" == name) {
                    if (m_argInfos[a].type == DataType::INT32) {
                        return argBuffers[a].scalarInt32;
                    } else if (m_argInfos[a].type == DataType::BOOL) {
                        return (argBuffers[a].scalarBool != 0);
                    } else {
                        return argBuffers[a].scalarDouble;
                    }
                }
            }
            if (m_stateAccessor.has_value() && m_statePtr && m_stateAccessor->getVar) {
                return m_stateAccessor->getVar(m_statePtr, name);
            }
            return 0.0;
        };

        {
            NoHeapAllocGuard allocGuard;

            for (size_t t = 0; t < spec.tickCount; ++t) {
                populateArgsForTick(t);
                invokeStep();

                // Validate outputs at tick t
                for (size_t v = 0; v < spec.validateStreams.size(); ++v) {
                    const auto& valStream = spec.validateStreams[v];
                    size_t argIdx = m_argInfos.size();
                    for (size_t a = 0; a < m_argInfos.size(); ++a) {
                        if (m_argInfos[a].name == valStream.portName || m_argInfos[a].name + "Port" == valStream.portName) {
                            argIdx = a;
                            break;
                        }
                    }

                    bool matched = false;
                    SignalScalarValue actualScalar = 0.0;
                    if (argIdx < m_argInfos.size()) {
                        if (valStream.isArrayPort) {
                            std::vector<SignalScalarValue> actualVec;
                            if (m_stateAccessor.has_value() && m_statePtr &&
                                m_stateAccessor->hasArrayVar &&
                                m_stateAccessor->getArrayVar &&
                                m_stateAccessor->hasArrayVar(m_statePtr, valStream.portName)) {
                                size_t arrSize = m_argInfos[argIdx].count > 0 ? m_argInfos[argIdx].count : 1;
                                if (t < valStream.tickValues.size() && !valStream.tickValues[t].empty()) {
                                    arrSize = valStream.tickValues[t].size();
                                } else if (!valStream.values.empty()) {
                                    arrSize = valStream.values.size();
                                }
                                actualVec.reserve(arrSize);
                                argBuffers[argIdx].doubleVec.resize(arrSize, 0.0);
                                for (size_t k = 0; k < arrSize; ++k) {
                                    double v = m_stateAccessor->getArrayVar(m_statePtr, valStream.portName, k);
                                    argBuffers[argIdx].doubleVec[k] = v;
                                    actualVec.push_back(v);
                                }
                            } else if (m_argInfos[argIdx].type == DataType::INT32) {
                                actualVec.reserve(argBuffers[argIdx].int32Vec.size());
                                for (auto v : argBuffers[argIdx].int32Vec) actualVec.push_back(v);
                            } else if (m_argInfos[argIdx].type == DataType::BOOL) {
                                actualVec.reserve(argBuffers[argIdx].boolVec.size());
                                for (auto v : argBuffers[argIdx].boolVec) actualVec.push_back(v != 0);
                            } else {
                                actualVec.reserve(argBuffers[argIdx].doubleVec.size());
                                for (double d : argBuffers[argIdx].doubleVec) actualVec.push_back(d);
                            }
                            matched = valStream.matches(actualVec, t);
                        } else {
                            if (m_argInfos[argIdx].type == DataType::INT32) {
                                actualScalar = argBuffers[argIdx].scalarInt32;
                            } else if (m_argInfos[argIdx].type == DataType::BOOL) {
                                actualScalar = (argBuffers[argIdx].scalarBool != 0);
                            } else {
                                actualScalar = argBuffers[argIdx].scalarDouble;
                            }
                            if (m_stateAccessor.has_value() && m_statePtr &&
                                m_stateAccessor->hasVar &&
                                m_stateAccessor->hasVar(m_statePtr, valStream.portName)) {
                                actualScalar = m_stateAccessor->getVar(m_statePtr, valStream.portName);
                            }
                            if (!valStream.baselinePort.empty()) {
                                SignalScalarValue baselineScalar = readPortScalarVal(valStream.baselinePort);
                                matched = valStream.matches(actualScalar, baselineScalar, t);
                                double act = toDoubleVal(actualScalar);
                                double exp = toDoubleVal(baselineScalar);
                                double err = std::abs(act - exp);
                                if (err > streamStats[v].maxAbsError || streamStats[v].sampleCount == 0) {
                                    streamStats[v].maxAbsError = err;
                                }
                                streamStats[v].sumErrorSq += (act - exp) * (act - exp);
                                streamStats[v].sumRefSq += exp * exp;
                                streamStats[v].sampleCount++;
                            } else {
                                matched = valStream.matches(actualScalar, t);
                                SignalScalarValue expectedScalar = 0.0;
                                if (!valStream.isArrayPort && t < valStream.values.size()) {
                                    expectedScalar = valStream.values[t];
                                } else if (t < valStream.tickValues.size() && !valStream.tickValues[t].empty()) {
                                    expectedScalar = valStream.tickValues[t][0];
                                }
                                double act = toDoubleVal(actualScalar);
                                double exp = toDoubleVal(expectedScalar);
                                double err = std::abs(act - exp);
                                if (err > streamStats[v].maxAbsError || streamStats[v].sampleCount == 0) {
                                    streamStats[v].maxAbsError = err;
                                }
                                streamStats[v].sumErrorSq += (act - exp) * (act - exp);
                                streamStats[v].sumRefSq += exp * exp;
                                streamStats[v].sampleCount++;
                            }
                        }
                    } else if (m_stateAccessor.has_value() && m_statePtr) {
                        if (valStream.isArrayPort && m_stateAccessor->getArrayVar) {
                            size_t arrSize = 1;
                            if (t < valStream.tickValues.size() && !valStream.tickValues[t].empty()) {
                                arrSize = valStream.tickValues[t].size();
                            } else if (!valStream.values.empty()) {
                                arrSize = valStream.values.size();
                            }
                            std::vector<SignalScalarValue> actualVec;
                            actualVec.reserve(arrSize);
                            for (size_t k = 0; k < arrSize; ++k) {
                                actualVec.push_back(m_stateAccessor->getArrayVar(m_statePtr, valStream.portName, k));
                            }
                            matched = valStream.matches(actualVec, t);
                        } else {
                            actualScalar = m_stateAccessor->getVar(m_statePtr, valStream.portName);
                        if (!valStream.baselinePort.empty()) {
                            SignalScalarValue baselineScalar = readPortScalarVal(valStream.baselinePort);
                            matched = valStream.matches(actualScalar, baselineScalar, t);
                            double act = toDoubleVal(actualScalar);
                            double exp = toDoubleVal(baselineScalar);
                            double err = std::abs(act - exp);
                            if (err > streamStats[v].maxAbsError || streamStats[v].sampleCount == 0) {
                                streamStats[v].maxAbsError = err;
                            }
                            streamStats[v].sumErrorSq += (act - exp) * (act - exp);
                            streamStats[v].sumRefSq += exp * exp;
                            streamStats[v].sampleCount++;
                        } else {
                            matched = valStream.matches(actualScalar, t);
                            SignalScalarValue expectedScalar = 0.0;
                            if (!valStream.isArrayPort && t < valStream.values.size()) {
                                expectedScalar = valStream.values[t];
                            } else if (t < valStream.tickValues.size() && !valStream.tickValues[t].empty()) {
                                expectedScalar = valStream.tickValues[t][0];
                            }
                            double act = toDoubleVal(actualScalar);
                            double exp = toDoubleVal(expectedScalar);
                            double err = std::abs(act - exp);
                            if (err > streamStats[v].maxAbsError || streamStats[v].sampleCount == 0) {
                                streamStats[v].maxAbsError = err;
                            }
                            streamStats[v].sumErrorSq += (act - exp) * (act - exp);
                            streamStats[v].sumRefSq += exp * exp;
                            streamStats[v].sampleCount++;
                        }
                        }
                    }

                    if (!matched) {
                        result.passed = false;
                        std::ostringstream ss;
                        ss << "Assertion failed on port '" << valStream.portName << "' at tick " << t << "\n";
                        ss << "  Expected: " << valStream.formatCondition(t);
                        ss << "\n  Actual:   ";
                        if (valStream.isArrayPort && argIdx < m_argInfos.size()) {
                            ss << "[";
                            if (m_argInfos[argIdx].type == DataType::INT32) {
                                for (size_t k = 0; k < argBuffers[argIdx].int32Vec.size(); ++k) {
                                    if (k > 0) ss << ", ";
                                    ss << argBuffers[argIdx].int32Vec[k];
                                }
                            } else if (m_argInfos[argIdx].type == DataType::BOOL) {
                                for (size_t k = 0; k < argBuffers[argIdx].boolVec.size(); ++k) {
                                    if (k > 0) ss << ", ";
                                    ss << (argBuffers[argIdx].boolVec[k] ? "true" : "false");
                                }
                            } else {
                                for (size_t k = 0; k < argBuffers[argIdx].doubleVec.size(); ++k) {
                                    if (k > 0) ss << ", ";
                                    ss << argBuffers[argIdx].doubleVec[k];
                                }
                            }
                            ss << "]";
                        } else {
                            if (std::holds_alternative<double>(actualScalar)) {
                                ss << std::get<double>(actualScalar);
                            } else if (std::holds_alternative<int32_t>(actualScalar)) {
                                ss << std::get<int32_t>(actualScalar);
                            } else if (std::holds_alternative<int64_t>(actualScalar)) {
                                ss << std::get<int64_t>(actualScalar);
                            } else if (std::holds_alternative<bool>(actualScalar)) {
                                ss << (std::get<bool>(actualScalar) ? "true" : "false");
                            }
                        }
                        ss << "\n  Input causal slice at tick " << t << ":\n";
                        for (size_t inIdx = 0; inIdx < m_argInfos.size(); ++inIdx) {
                            if (m_argInfos[inIdx].role == FunctionArgInfo::Role::Input) {
                                ss << "    " << m_argInfos[inIdx].name << " = ";
                                if (inIdx < argBuffers.size()) {
                                    if (m_argInfos[inIdx].type == DataType::INT32 && !argBuffers[inIdx].int32Vec.empty()) {
                                        ss << argBuffers[inIdx].int32Vec[0];
                                    } else if (m_argInfos[inIdx].type == DataType::BOOL && !argBuffers[inIdx].boolVec.empty()) {
                                        ss << (argBuffers[inIdx].boolVec[0] ? "true" : "false");
                                    } else if (!argBuffers[inIdx].doubleVec.empty()) {
                                        ss << argBuffers[inIdx].doubleVec[0];
                                    } else if (m_argInfos[inIdx].type == DataType::INT32) {
                                        ss << argBuffers[inIdx].scalarInt32;
                                    } else if (m_argInfos[inIdx].type == DataType::BOOL) {
                                        ss << (argBuffers[inIdx].scalarBool ? "true" : "false");
                                    } else {
                                        ss << argBuffers[inIdx].scalarDouble;
                                    }
                                }
                                ss << "\n";
                            }
                        }
                        result.errorMessage = ss.str();
                        result.ticksExecuted = t;
                        return result;
                    }
                }
            }

            result.heapAllocations = allocGuard.getDeltaAllocations();
        }

        // Post-execution stream evaluation (SNR and statistical error aggregation)
        for (size_t v = 0; v < spec.validateStreams.size(); ++v) {
            const auto& valStream = spec.validateStreams[v];
            const auto& st = streamStats[v];
            if (valStream.kind == AssertionKind::Snr || valStream.kind == AssertionKind::MaxError) {
                result.statisticalMetrics.hasMetrics = true;
                result.statisticalMetrics.peakAbsoluteError = st.maxAbsError;
                result.statisticalMetrics.rmsError = std::sqrt(st.sumErrorSq / std::max<size_t>(1, st.sampleCount));
                if (st.sumErrorSq == 0.0) {
                    result.statisticalMetrics.snrDb = 999.0;
                } else if (st.sumRefSq == 0.0) {
                    result.statisticalMetrics.snrDb = -999.0;
                } else {
                    result.statisticalMetrics.snrDb = 10.0 * std::log10(st.sumRefSq / st.sumErrorSq);
                }
                result.statisticalMetrics.sampleCount = st.sampleCount;
            }

            if (valStream.kind == AssertionKind::Snr) {
                double snr = result.statisticalMetrics.snrDb;
                if (snr < valStream.minSnr) {
                    result.passed = false;
                    std::ostringstream ss;
                    ss << "SNR assertion failed on port '" << valStream.portName << "':\n";
                    ss << "  Expected: SNR >= " << valStream.minSnr << " dB\n";
                    ss << "  Actual:   SNR = " << snr << " dB\n";
                    ss << "  Peak Absolute Error: " << st.maxAbsError << "\n";
                    ss << "  RMS Error: " << result.statisticalMetrics.rmsError << "\n";
                    result.errorMessage = ss.str();
                    return result;
                }
            }
        }

        result.ticksExecuted = spec.tickCount;
        // 200 samples of >= 10 us batches each: ~2 ms of measurement per test.
        result.perfMetrics = PerfAnalyzer::profile(50, 200, [&]() {
            invokeStep();
        });

        return result;
}

bool FunctionTestRunner::stepTick(void* processFn) {
    void* fn = processFn ? processFn : (m_invokerPointer ? m_invokerPointer : m_directFunctionPointer);
    if (!fn) {
        return false;
    }
    if (m_invokerPointer) {
        std::vector<void*> invokerArgs(m_argInfos.size(), nullptr);
        for (size_t i = 0; i < m_argInfos.size(); ++i) {
            if (m_argInfos[i].role == FunctionArgInfo::Role::State) {
                invokerArgs[i] = m_statePtr;
            }
        }
        auto* invoker = reinterpret_cast<int32_t(*)(void**)>(m_invokerPointer);
        invoker(invokerArgs.data());
        return true;
    }
    return false;
}

} // namespace strd::test
