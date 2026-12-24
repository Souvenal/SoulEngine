#include "MetalWindow.h"

#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#import <QuartzCore/CAMetalLayer.h>

namespace SoulEngine {

auto SetMetalLayer(GLFWwindow* Window, CA::MetalLayer* Layer) -> void {
    NSWindow* NativeWindow = glfwGetCocoaWindow(Window);
    NSView*   View         = NativeWindow.contentView;
    View.layer             = (__bridge CAMetalLayer*)Layer;
    View.wantsLayer        = Layer != nullptr;
}

} // namespace SoulEngine
