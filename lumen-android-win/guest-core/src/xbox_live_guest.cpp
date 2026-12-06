// The Xbox Live JNI classes for liblumen-core.so (replaces mcpelauncher-client/src/jni/xbox_live.cpp): no MSA
// daemon and no CLL telemetry in this stage, so sign-in fails the way a Linux run without msa-daemon does
// ("Could not connect to the daemon"); everything else is the Linux code.
#include <FileUtil.h>
#include <mcpelauncher/path_helper.h>
#include <log.h>
#include "jni/xbox_live.h"

static constexpr const char* NO_DAEMON = "Could not connect to the daemon";

static void logNoDaemonOnce() {
    static bool logged = false;
    if (!logged) {
        logged = true;
        Log::error("XboxLiveHelper", "Failed to connect to the daemon: no MSA daemon in the Windows guest core");
    }
}

std::shared_ptr<FakeJni::JString> XboxInterop::getLocalStoragePath(std::shared_ptr<Context> context) {
    return std::make_shared<FakeJni::JString>(PathHelper::getPrimaryDataDirectory());
}

std::shared_ptr<FakeJni::JString> XboxInterop::readConfigFile(std::shared_ptr<Context> context) {
    std::string str;
    if(!FileUtil::readFile(PathHelper::findGameFile("assets/xboxservices.config"), str))
        str = "{}";
    return std::make_shared<FakeJni::JString>(str);
}

std::shared_ptr<FakeJni::JString> XboxInterop::getLocale() {
    return std::make_shared<FakeJni::JString>("en");
}

void XboxInterop::invokeMSA(std::shared_ptr<Context> context, FakeJni::JInt requestCode, FakeJni::JBoolean isProd,
                            std::shared_ptr<FakeJni::JString> cid) {
    Log::info("XboxInterop", "InvokeMSA: requestCode=%i cid=%s", requestCode, cid->asStdString().c_str());
    FakeJni::Jvm const *vm = &FakeJni::JniEnv::getCurrentEnv()->getVM();

    if(requestCode == 1) {  // Silent sign in
        logNoDaemonOnce();
        ticketCallback(*vm, "", requestCode, TICKET_UNKNOWN_ERROR, NO_DAEMON);
    } else if(requestCode == 6) {  // Sign out
        signOutCallback();
    } else {
        throw std::runtime_error("Unsupported requestCode");
    }
}

void XboxInterop::invokeAuthFlow(FakeJni::JLong userPtr, std::shared_ptr<Activity> activity, FakeJni::JBoolean isProd,
                                 std::shared_ptr<FakeJni::JString> signInText) {
    Log::info("XboxInterop", "InvokeAuthFlow");
    FakeJni::Jvm const *vm = &FakeJni::JniEnv::getCurrentEnv()->getVM();
    logNoDaemonOnce();
    authFlowCallback(*vm, userPtr, AUTH_FLOW_ERROR, "");
}

// CLL telemetry: off in this stage (Linux spools events to <data>/cll_events and uploads them)
void XboxInterop::initCLL(std::shared_ptr<Context> arg0, std::shared_ptr<FakeJni::JString> arg1) {
}

void XboxInterop::logCLL(std::shared_ptr<FakeJni::JString> ticket, std::shared_ptr<FakeJni::JString> name, std::shared_ptr<FakeJni::JString> data) {
}

void XboxInterop::ticketCallback(FakeJni::Jvm const &vm, std::string const &ticket, int requestCode, int errorCode,
                                 std::string const &error) {
    FakeJni::LocalFrame env(vm);
    auto callback = getDescriptor()->getMethod("(Ljava/lang/String;IILjava/lang/String;)V", "ticket_callback");
    auto ticketRef = env.getJniEnv().createLocalReference(std::make_shared<FakeJni::JString>(ticket));
    auto errorStrRef = env.getJniEnv().createLocalReference(std::make_shared<FakeJni::JString>(error));
    callback->invoke(env.getJniEnv(), getDescriptor().get(), ticketRef, requestCode, errorCode, errorStrRef);
}

void XboxInterop::authFlowCallback(FakeJni::Jvm const &vm, FakeJni::JLong userPtr, int status, std::string const &cid) {
    FakeJni::LocalFrame env(vm);
    auto callback = getDescriptor()->getMethod("(JILjava/lang/String;)V", "auth_flow_callback");
    auto cidRef = env.getJniEnv().createLocalReference(std::make_shared<FakeJni::JString>(cid));
    callback->invoke(env.getJniEnv(), getDescriptor().get(), userPtr, status, cidRef);
}

void XboxInterop::signOutCallback() {
    FakeJni::LocalFrame env;
    auto callback = getDescriptor()->getMethod("()V", "sign_out_callback");
    callback->invoke(env.getJniEnv(), getDescriptor().get());
}

void XboxInterop::invokeXBLogin(FakeJni::Jvm const &vm, FakeJni::JLong userPtr, std::string const &ticket,
                                std::shared_ptr<XboxLoginCallback> callback) {
    FakeJni::LocalFrame env(vm);
    auto fn = getDescriptor()->getMethod("(JLjava/lang/String;Lcom/microsoft/xbox/idp/interop/Interop$XBLoginCallback;)V", "invoke_xb_login");
    auto ticketRef = env.getJniEnv().createLocalReference(std::make_shared<FakeJni::JString>(ticket));
    auto callbackRef = env.getJniEnv().createLocalReference(callback);
    fn->invoke(env.getJniEnv(), getDescriptor().get(), userPtr, ticketRef, callbackRef);
}

void XboxInterop::invokeEventInitialization(FakeJni::Jvm const &vm, FakeJni::JLong userPtr, std::string const &ticket,
                                            std::shared_ptr<XboxLoginCallback> callback) {
    FakeJni::LocalFrame env(vm);
    auto fn = getDescriptor()->getMethod("(JLjava/lang/String;Lcom/microsoft/xbox/idp/interop/Interop$EventInitializationCallback;)V", "invoke_event_initialization");
    auto ticketRef = env.getJniEnv().createLocalReference(std::make_shared<FakeJni::JString>(ticket));
    auto callbackRef = env.getJniEnv().createLocalReference(callback);
    fn->invoke(env.getJniEnv(), getDescriptor().get(), userPtr, ticketRef, callbackRef);
}

void XboxLoginCallback::onLogin(FakeJni::JLong nativePtr, FakeJni::JBoolean newAccount) {
    XboxInterop::invokeEventInitialization(jvm, userPtr, ticket,
                                           std::static_pointer_cast<XboxLoginCallback>(shared_from_this()));
}

void XboxLoginCallback::onSuccess() {
    XboxInterop::authFlowCallback(jvm, userPtr, XboxInterop::AUTH_FLOW_OK, cid);
}

void XboxLoginCallback::onError(int httpStatus, int status, std::shared_ptr<FakeJni::JString> message) {
    XboxInterop::authFlowCallback(jvm, userPtr, XboxInterop::AUTH_FLOW_ERROR, "");
}

std::shared_ptr<FakeJni::JString> XboxLocalStorage::getPath(std::shared_ptr<Context> context) {
    return XboxInterop::getLocalStoragePath(context);
}
