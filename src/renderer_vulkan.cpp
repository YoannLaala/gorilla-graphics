#include "renderer.hpp"
#include "window.hpp"

#include <vulkan/vulkan.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>

namespace Gorilla::Graphics
{
    namespace
    {
        constexpr auto color_format = vk::Format::eR8G8B8A8Srgb;
        constexpr auto depth_format = vk::Format::eD32Sfloat;

        struct Buffer
        {
            vk::UniqueDeviceMemory memory;
            vk::UniqueBuffer resource;
        };

        struct Attachment
        {
            vk::UniqueDeviceMemory memory;
            vk::UniqueImage image;
            vk::UniqueImageView view;
        };

        vk::ImageSubresourceRange whole_image(vk::ImageAspectFlags aspect, uint32_t layers = 1)
        {
            return {aspect, 0, 1, 0, layers};
        }

        void transition(vk::CommandBuffer commands, vk::Image image, vk::ImageAspectFlags aspect,
                        vk::ImageLayout previous, vk::ImageLayout next,
                        vk::PipelineStageFlags source, vk::PipelineStageFlags destination,
                        vk::AccessFlags source_access = {}, vk::AccessFlags destination_access = {}, uint32_t layers = 1)
        {
            vk::ImageMemoryBarrier barrier(source_access, destination_access, previous, next,
                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, whole_image(aspect, layers));
            commands.pipelineBarrier(source, destination, {}, nullptr, nullptr, barrier);
        }
    }

    struct Renderer::State
    {
        vk::UniqueInstance instance;
        struct Surface
        {
            vk::Instance instance;
            vk::SurfaceKHR handle;
            ~Surface()
            {
                if (handle)
                    instance.destroySurfaceKHR(handle);
            }
            explicit operator bool() const { return bool(handle); }
            vk::SurfaceKHR operator*() const { return handle; }
        } surface;
        vk::PhysicalDevice physical;
        uint32_t family = 0;
        vk::UniqueDevice device;
        vk::Queue queue;

        vk::UniqueCommandPool pool;
        vk::UniqueCommandBuffer commands;
        vk::UniqueFence fence;
        vk::UniqueSemaphore acquired;
        vk::UniqueSwapchainKHR swapchain;
        std::vector<vk::Image> swap_images;
        std::vector<vk::UniqueSemaphore> rendered;
        vk::Extent2D surface_extent;

        vk::UniqueDescriptorSetLayout texture_layout;
        vk::UniqueDescriptorPool descriptors;
        vk::DescriptorSet texture_set;
        vk::UniqueSampler sampler;
        Attachment environment;
        vk::UniquePipelineLayout layout;
        vk::UniquePipeline pipeline;
        Attachment color;
        Attachment depth;
        vk::Extent2D extent;
        Buffer vertex_buffer;
        Buffer index_buffer;
        Buffer draw_buffer;
        Buffer image_buffer;
        Attachment video_image;
        vk::Extent2D video_extent;
        uint32_t index_count = 0;
        uint32_t draw_count = 0;
        bool recreate_surface = false;

        explicit State(Window* window)
        {
            vk::ApplicationInfo app("Gorilla", 1, "Gorilla", 1, VK_API_VERSION_1_3);
            std::vector<const char*> extensions;
            if (window)
            {
                extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
                extensions.push_back(Window::surface_extension());
            }

            vk::InstanceCreateFlags flags{};
#if defined(__APPLE__)
            extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
            flags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
#endif
            instance = vk::createInstanceUnique(vk::InstanceCreateInfo(flags, &app, 0, nullptr,
                static_cast<uint32_t>(extensions.size()), extensions.data()));
            if (window)
            {
                surface.instance = *instance;
                surface.handle = window->create_surface(*instance);
            }

            for (auto candidate : instance->enumeratePhysicalDevices())
            {
                if (candidate.getProperties().apiVersion < VK_API_VERSION_1_3)
                    continue;

                vk::PhysicalDeviceDynamicRenderingFeatures dynamic_rendering;
                vk::PhysicalDeviceFeatures2 features;
                features.pNext = &dynamic_rendering;
                candidate.getFeatures2(&features);
                if (!dynamic_rendering.dynamicRendering)
                    continue;

                const auto families = candidate.getQueueFamilyProperties();
                for (uint32_t i = 0; i < families.size(); ++i)
                {
                    if (!(families[i].queueFlags & vk::QueueFlagBits::eGraphics))
                        continue;
                    if (surface && !candidate.getSurfaceSupportKHR(i, *surface))
                        continue;
                    physical = candidate;
                    family = i;
                    break;
                }
                if (physical)
                    break;
            }

            if (!physical)
                throw std::runtime_error("No Vulkan 1.3 graphics device with dynamic rendering");

            std::vector<const char*> device_extensions;
            if (surface)
                device_extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
            for (const auto& extension : physical.enumerateDeviceExtensionProperties())
            {
                if (std::strcmp(extension.extensionName, "VK_KHR_portability_subset") == 0)
                    device_extensions.push_back("VK_KHR_portability_subset");
            }

            float priority = 1.0f;
            vk::DeviceQueueCreateInfo queue_info({}, family, 1, &priority);
            vk::PhysicalDeviceDynamicRenderingFeatures dynamic_rendering(true);
            vk::DeviceCreateInfo device_info({}, 1, &queue_info, 0, nullptr,
                static_cast<uint32_t>(device_extensions.size()), device_extensions.data());
            device_info.pNext = &dynamic_rendering;
            device = physical.createDeviceUnique(device_info);
            queue = device->getQueue(family, 0);

            pool = device->createCommandPoolUnique({vk::CommandPoolCreateFlagBits::eResetCommandBuffer, family});
            auto allocated = device->allocateCommandBuffersUnique({*pool, vk::CommandBufferLevel::ePrimary, 1});
            commands = std::move(allocated.front());
            fence = device->createFenceUnique({vk::FenceCreateFlagBits::eSignaled});
            acquired = device->createSemaphoreUnique({});
            vk::PushConstantRange parameters(vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
                0, sizeof(View));
            const std::array bindings{
                vk::DescriptorSetLayoutBinding(0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eFragment),
                vk::DescriptorSetLayoutBinding(1, vk::DescriptorType::eSampler, 1, vk::ShaderStageFlagBits::eFragment)
            };
            texture_layout = device->createDescriptorSetLayoutUnique(vk::DescriptorSetLayoutCreateInfo({}, bindings));
            const std::array descriptor_sizes{
                vk::DescriptorPoolSize(vk::DescriptorType::eSampledImage, 1),
                vk::DescriptorPoolSize(vk::DescriptorType::eSampler, 1)
            };
            descriptors = device->createDescriptorPoolUnique(vk::DescriptorPoolCreateInfo({}, 1, descriptor_sizes));
            texture_set = device->allocateDescriptorSets(vk::DescriptorSetAllocateInfo(*descriptors, *texture_layout)).front();
            sampler = device->createSamplerUnique({{}, vk::Filter::eLinear, vk::Filter::eLinear,
                vk::SamplerMipmapMode::eNearest, vk::SamplerAddressMode::eClampToEdge,
                vk::SamplerAddressMode::eClampToEdge, vk::SamplerAddressMode::eClampToEdge});
            layout = device->createPipelineLayoutUnique(vk::PipelineLayoutCreateInfo({}, 1, &*texture_layout, 1, &parameters));
        }

        ~State()
        {
            if (device)
            {
                try { device->waitIdle(); }
                catch (const vk::SystemError&) {}
            }
        }

        uint32_t memory_type(uint32_t mask, vk::MemoryPropertyFlags flags) const
        {
            const auto properties = physical.getMemoryProperties();
            for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
            {
                if ((mask & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags)
                    return i;
            }
            throw std::runtime_error("No compatible Vulkan memory type");
        }

        Buffer host_buffer(size_t bytes, vk::BufferUsageFlags usage, const void* source = nullptr)
        {
            Buffer result;
            result.resource = device->createBufferUnique({{}, bytes, usage, vk::SharingMode::eExclusive});
            const auto requirements = device->getBufferMemoryRequirements(*result.resource);
            const uint32_t index = memory_type(requirements.memoryTypeBits,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
            result.memory = device->allocateMemoryUnique({requirements.size, index});
            device->bindBufferMemory(*result.resource, *result.memory, 0);
            if (source)
            {
                void* data = device->mapMemory(*result.memory, 0, bytes);
                std::memcpy(data, source, bytes);
                device->unmapMemory(*result.memory);
            }
            return result;
        }

        Attachment attachment(vk::Extent2D size, vk::Format format, vk::ImageUsageFlags use,
                              vk::ImageAspectFlags aspect, uint32_t layers = 1)
        {
            Attachment result;
            const auto flags = layers == 6 ? vk::ImageCreateFlagBits::eCubeCompatible : vk::ImageCreateFlags{};
            result.image = device->createImageUnique({flags, vk::ImageType::e2D, format,
                {size.width, size.height, 1}, 1, layers, vk::SampleCountFlagBits::e1,
                vk::ImageTiling::eOptimal, use, vk::SharingMode::eExclusive});
            const auto requirements = device->getImageMemoryRequirements(*result.image);
            const uint32_t index = memory_type(requirements.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal);
            result.memory = device->allocateMemoryUnique({requirements.size, index});
            device->bindImageMemory(*result.image, *result.memory, 0);
            const auto type = layers == 6 ? vk::ImageViewType::eCube : vk::ImageViewType::e2D;
            result.view = device->createImageViewUnique({{}, *result.image, type,
                format, {}, whole_image(aspect, layers)});
            return result;
        }

        void wait_frame() const
        {
            if (device->waitForFences(*fence, true, std::numeric_limits<uint64_t>::max()) != vk::Result::eSuccess)
                throw std::runtime_error("Vulkan frame wait failed");
        }

        void resize(vk::Extent2D size)
        {
            device->waitIdle();
            if (surface)
            {
                auto capabilities = physical.getSurfaceCapabilitiesKHR(*surface);
                auto formats = physical.getSurfaceFormatsKHR(*surface);
                if (formats.empty() || !(capabilities.supportedUsageFlags & vk::ImageUsageFlagBits::eTransferDst))
                    throw std::runtime_error("Vulkan swapchain cannot receive the rendered frame");

                auto format = formats.front();
                for (const auto& candidate : formats)
                {
                    if (candidate.format == vk::Format::eB8G8R8A8Srgb || candidate.format == color_format)
                    {
                        format = candidate;
                        break;
                    }
                }
                const auto features = physical.getFormatProperties(format.format);
                if (!(features.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst))
                    throw std::runtime_error("Vulkan swapchain format does not support blitting");

                auto actual_size = capabilities.currentExtent;
                if (actual_size.width == std::numeric_limits<uint32_t>::max())
                {
                    actual_size.width = std::clamp(size.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
                    actual_size.height = std::clamp(size.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
                }

                uint32_t count = capabilities.minImageCount + 1;
                if (capabilities.maxImageCount > 0)
                    count = std::min(count, capabilities.maxImageCount);
                auto alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
                for (auto candidate : {vk::CompositeAlphaFlagBitsKHR::eOpaque, vk::CompositeAlphaFlagBitsKHR::ePreMultiplied,
                    vk::CompositeAlphaFlagBitsKHR::ePostMultiplied, vk::CompositeAlphaFlagBitsKHR::eInherit})
                {
                    if (capabilities.supportedCompositeAlpha & candidate)
                    {
                        alpha = candidate;
                        break;
                    }
                }

                auto next = device->createSwapchainKHRUnique({{}, *surface, count, format.format, format.colorSpace,
                    actual_size, 1, vk::ImageUsageFlagBits::eTransferDst, vk::SharingMode::eExclusive,
                    0, nullptr, capabilities.currentTransform, alpha, vk::PresentModeKHR::eFifo, true,
                    swapchain ? *swapchain : vk::SwapchainKHR{}});
                swap_images = device->getSwapchainImagesKHR(*next);
                rendered.clear();
                for (size_t i = 0; i < swap_images.size(); ++i)
                    rendered.push_back(device->createSemaphoreUnique({}));
                swapchain = std::move(next);
                surface_extent = actual_size;
            }

            auto next_color = attachment(size, color_format,
                vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
                vk::ImageAspectFlagBits::eColor);
            auto next_depth = attachment(size, depth_format, vk::ImageUsageFlagBits::eDepthStencilAttachment,
                vk::ImageAspectFlagBits::eDepth);
            std::swap(color, next_color);
            std::swap(depth, next_depth);
            extent = size;
            recreate_surface = false;
        }
        std::optional<uint32_t> acquire()
        {
            uint32_t image_index = 0;
            if (swapchain)
            {
                try
                {
                    const auto image = device->acquireNextImageKHR(*swapchain,
                        std::numeric_limits<uint64_t>::max(), *acquired);
                    image_index = image.value;
                    recreate_surface = image.result == vk::Result::eSuboptimalKHR;
                }
                catch (const vk::OutOfDateKHRError&)
                {
                    recreate_surface = true;
                    return std::nullopt;
                }
            }

            return image_index;
        }

        void copy_to_swap(vk::Image source, vk::Extent2D source_extent, uint32_t image_index)
        {
            auto command = *commands;
            if (swapchain)
            {
                const auto image = swap_images[image_index];
                transition(command, image, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
                    vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits::eTopOfPipe,
                    vk::PipelineStageFlagBits::eTransfer, {}, vk::AccessFlagBits::eTransferWrite);
                const vk::ImageSubresourceLayers layers(vk::ImageAspectFlagBits::eColor, 0, 0, 1);
                const vk::ImageBlit blit(layers, {{{0, 0, 0}, {int32_t(source_extent.width), int32_t(source_extent.height), 1}}},
                    layers, {{{0, 0, 0}, {int32_t(surface_extent.width), int32_t(surface_extent.height), 1}}});
                command.blitImage(source, vk::ImageLayout::eTransferSrcOptimal, image,
                    vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eNearest);
                transition(command, image, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eTransferDstOptimal,
                    vk::ImageLayout::ePresentSrcKHR, vk::PipelineStageFlagBits::eTransfer,
                    vk::PipelineStageFlagBits::eBottomOfPipe, vk::AccessFlagBits::eTransferWrite);
            }

        }

        void submit(vk::CommandBuffer command, uint32_t image_index)
        {
            vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eTransfer;
            vk::SubmitInfo submission(0, nullptr, nullptr, 1, &command);
            if (swapchain)
            {
                submission.setWaitSemaphores(*acquired).setWaitDstStageMask(wait_stage)
                    .setSignalSemaphores(*rendered[image_index]);
            }

            device->resetFences(*fence);
            queue.submit(submission, *fence);
            if (swapchain)
            {
                try
                {
                    const auto present = queue.presentKHR(vk::PresentInfoKHR(*rendered[image_index],
                        *swapchain, image_index));
                    recreate_surface |= present == vk::Result::eSuboptimalKHR;
                }
                catch (const vk::OutOfDateKHRError&)
                {
                    recreate_surface = true;
                }
            }

        }
    };

    Renderer::Renderer(Window* window)
        : m_state(std::make_unique<State>(window))
    {
    }

    Renderer::~Renderer() = default;

    void Renderer::set_environment(uint32_t size, std::span<const uint8_t> faces)
    {
        if (!size || size > 4096 || faces.size() != size_t(size) * size * 6 * 4)
            throw std::invalid_argument("Invalid environment cubemap");

        auto& state = *m_state;
        state.wait_frame();
        auto staging = state.host_buffer(faces.size(), vk::BufferUsageFlagBits::eTransferSrc, faces.data());
        auto environment = state.attachment({size, size}, color_format,
            vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst, vk::ImageAspectFlagBits::eColor, 6);

        auto command = *state.commands;
        command.reset();
        command.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        transition(command, *environment.image, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
            vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits::eTopOfPipe,
            vk::PipelineStageFlagBits::eTransfer, {}, vk::AccessFlagBits::eTransferWrite, 6);
        const vk::BufferImageCopy copy(0, 0, 0, {vk::ImageAspectFlagBits::eColor, 0, 0, 6}, {}, {size, size, 1});
        command.copyBufferToImage(*staging.resource, *environment.image, vk::ImageLayout::eTransferDstOptimal, copy);
        transition(command, *environment.image, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eTransferDstOptimal,
            vk::ImageLayout::eShaderReadOnlyOptimal, vk::PipelineStageFlagBits::eTransfer,
            vk::PipelineStageFlagBits::eFragmentShader, vk::AccessFlagBits::eTransferWrite,
            vk::AccessFlagBits::eShaderRead, 6);
        command.end();
        state.device->resetFences(*state.fence);
        state.queue.submit(vk::SubmitInfo(0, nullptr, nullptr, 1, &command), *state.fence);
        state.wait_frame();

        const vk::DescriptorImageInfo image({}, *environment.view, vk::ImageLayout::eShaderReadOnlyOptimal);
        const vk::DescriptorImageInfo sampler(*state.sampler);
        const std::array writes{
            vk::WriteDescriptorSet(state.texture_set, 0, 0, 1, vk::DescriptorType::eSampledImage, &image),
            vk::WriteDescriptorSet(state.texture_set, 1, 0, 1, vk::DescriptorType::eSampler, &sampler)
        };
        state.device->updateDescriptorSets(writes, nullptr);
        std::swap(state.environment, environment);
    }

    void Renderer::set_shaders(std::span<const uint32_t> vertex, std::span<const uint32_t> fragment)
    {
        auto& state = *m_state;
        state.wait_frame();
        const auto vertex_module = state.device->createShaderModuleUnique({{}, vertex.size_bytes(), vertex.data()});
        const auto fragment_module = state.device->createShaderModuleUnique({{}, fragment.size_bytes(), fragment.data()});

        const std::array stages{
            vk::PipelineShaderStageCreateInfo({}, vk::ShaderStageFlagBits::eVertex, *vertex_module, "main"),
            vk::PipelineShaderStageCreateInfo({}, vk::ShaderStageFlagBits::eFragment, *fragment_module, "main")
        };
        const std::array bindings{
            vk::VertexInputBindingDescription(0, sizeof(Vertex), vk::VertexInputRate::eVertex),
            vk::VertexInputBindingDescription(1, sizeof(DrawInstance), vk::VertexInputRate::eInstance)
        };
        const std::array attributes{
            vk::VertexInputAttributeDescription(0, 0, vk::Format::eR32G32B32Sfloat, offsetof(Vertex, position)),
            vk::VertexInputAttributeDescription(1, 0, vk::Format::eR32G32B32Sfloat, offsetof(Vertex, normal)),
            vk::VertexInputAttributeDescription(2, 0, vk::Format::eR32G32Sfloat, offsetof(Vertex, texcoord)),
            vk::VertexInputAttributeDescription(3, 1, vk::Format::eR32G32B32A32Sfloat, offsetof(DrawInstance, position_scale)),
            vk::VertexInputAttributeDescription(4, 1, vk::Format::eR32G32Sfloat, offsetof(DrawInstance, surface))
        };

        const vk::PipelineVertexInputStateCreateInfo vertex_input({}, bindings, attributes);
        const vk::PipelineInputAssemblyStateCreateInfo assembly({}, vk::PrimitiveTopology::eTriangleList);
        const vk::PipelineViewportStateCreateInfo viewport({}, 1, nullptr, 1, nullptr);
        const vk::PipelineRasterizationStateCreateInfo rasterization({}, false, false, vk::PolygonMode::eFill,
            vk::CullModeFlagBits::eNone, vk::FrontFace::eCounterClockwise, false, 0, 0, 0, 1);
        const vk::PipelineMultisampleStateCreateInfo multisample({}, vk::SampleCountFlagBits::e1);
        const vk::PipelineDepthStencilStateCreateInfo depth({}, true, true, vk::CompareOp::eLessOrEqual);
        vk::PipelineColorBlendAttachmentState blend_attachment{};
        blend_attachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG
            | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
        const vk::PipelineColorBlendStateCreateInfo blend({}, false, vk::LogicOp::eCopy, 1, &blend_attachment);
        const std::array dynamic_states{vk::DynamicState::eViewport, vk::DynamicState::eScissor};
        const vk::PipelineDynamicStateCreateInfo dynamic({}, dynamic_states);
        const vk::PipelineRenderingCreateInfo rendering(0, 1, &color_format, depth_format);
        vk::GraphicsPipelineCreateInfo pipeline({}, stages, &vertex_input, &assembly, nullptr, &viewport,
            &rasterization, &multisample, &depth, &blend, &dynamic, *state.layout);
        pipeline.pNext = &rendering;
        state.pipeline = state.device->createGraphicsPipelineUnique({}, pipeline).value;
    }

    void Renderer::set_geometry(std::span<const Vertex> vertices, std::span<const uint32_t> indices,
                                std::span<const DrawInstance> instances)
    {
        if (vertices.empty() || indices.empty() || instances.empty()
            || indices.size() > std::numeric_limits<uint32_t>::max()
            || instances.size() > std::numeric_limits<uint32_t>::max())
            throw std::runtime_error("Invalid geometry or draw instance count");

        auto& state = *m_state;
        state.wait_frame();
        auto vertex = state.host_buffer(vertices.size_bytes(), vk::BufferUsageFlagBits::eVertexBuffer, vertices.data());
        auto index = state.host_buffer(indices.size_bytes(), vk::BufferUsageFlagBits::eIndexBuffer, indices.data());
        auto draws = state.host_buffer(instances.size_bytes(), vk::BufferUsageFlagBits::eVertexBuffer, instances.data());
        std::swap(vertex, state.vertex_buffer);
        std::swap(index, state.index_buffer);
        std::swap(draws, state.draw_buffer);
        state.index_count = static_cast<uint32_t>(indices.size());
        state.draw_count = static_cast<uint32_t>(instances.size());
    }

    bool Renderer::draw(const View& view, uint32_t width, uint32_t height, Image* capture)
    {
        auto& state = *m_state;
        if (!width || !height)
            return false;
        if (!state.pipeline || state.index_count == 0 || !state.environment.image)
            throw std::runtime_error("Renderer requires shaders, geometry and an environment");

        state.wait_frame();
        if (state.extent != vk::Extent2D(width, height) || state.recreate_surface)
            state.resize({width, height});

        const auto acquired = state.acquire();
        if (!acquired)
            return false;
        const auto image_index = *acquired;

        auto command = *state.commands;
        command.reset();
        command.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        transition(command, *state.color.image, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
            vk::ImageLayout::eColorAttachmentOptimal, vk::PipelineStageFlagBits::eTopOfPipe,
            vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, vk::AccessFlagBits::eColorAttachmentWrite);
        transition(command, *state.depth.image, vk::ImageAspectFlagBits::eDepth, vk::ImageLayout::eUndefined,
            vk::ImageLayout::eDepthStencilAttachmentOptimal, vk::PipelineStageFlagBits::eTopOfPipe,
            vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests,
            {}, vk::AccessFlagBits::eDepthStencilAttachmentWrite);

        vk::RenderingAttachmentInfo color_info(*state.color.view, vk::ImageLayout::eColorAttachmentOptimal,
            vk::ResolveModeFlagBits::eNone, {}, vk::ImageLayout::eUndefined, vk::AttachmentLoadOp::eClear,
            vk::AttachmentStoreOp::eStore, vk::ClearColorValue(std::array<float, 4>{0.025f, 0.035f, 0.055f, 1.0f}));
        const vk::RenderingAttachmentInfo depth_info(*state.depth.view, vk::ImageLayout::eDepthStencilAttachmentOptimal,
            vk::ResolveModeFlagBits::eNone, {}, vk::ImageLayout::eUndefined, vk::AttachmentLoadOp::eClear,
            vk::AttachmentStoreOp::eDontCare, vk::ClearDepthStencilValue(1.0f, 0));
        command.beginRendering(vk::RenderingInfo({}, {{0, 0}, state.extent}, 1, 0, 1, &color_info, &depth_info));
        command.setViewport(0, vk::Viewport(0, 0, float(width), float(height), 0, 1));
        command.setScissor(0, vk::Rect2D({}, state.extent));
        command.bindPipeline(vk::PipelineBindPoint::eGraphics, *state.pipeline);
        command.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *state.layout, 0, state.texture_set, nullptr);
        command.pushConstants<View>(*state.layout, vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
            0, view);
        const std::array buffers{*state.vertex_buffer.resource, *state.draw_buffer.resource};
        const std::array<vk::DeviceSize, 2> offsets{0, 0};
        command.bindVertexBuffers(0, buffers, offsets);
        command.bindIndexBuffer(*state.index_buffer.resource, 0, vk::IndexType::eUint32);
        command.drawIndexed(state.index_count, state.draw_count, 0, 0, 0);
        command.endRendering();

        transition(command, *state.color.image, vk::ImageAspectFlagBits::eColor,
            vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eTransferSrcOptimal,
            vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eTransfer,
            vk::AccessFlagBits::eColorAttachmentWrite, vk::AccessFlagBits::eTransferRead);
        state.copy_to_swap(*state.color.image, state.extent, image_index);
        Buffer readback;
        const size_t bytes = size_t(width) * height * 4;
        if (capture)
        {
            readback = state.host_buffer(bytes, vk::BufferUsageFlagBits::eTransferDst);
            const vk::BufferImageCopy copy(0, 0, 0, {vk::ImageAspectFlagBits::eColor, 0, 0, 1}, {}, {width, height, 1});
            command.copyImageToBuffer(*state.color.image, vk::ImageLayout::eTransferSrcOptimal, *readback.resource, copy);
        }
        command.end();

        state.submit(command, image_index);
        if (capture)
        {
            state.wait_frame();
            capture->rgba.resize(bytes);
            const auto* data = state.device->mapMemory(*readback.memory, 0, bytes);
            std::memcpy(capture->rgba.data(), data, bytes);
            state.device->unmapMemory(*readback.memory);
            capture->width = width;
            capture->height = height;
        }

        return true;
    }

    bool Renderer::draw_image(const Image& image, uint32_t width, uint32_t height)
    {
        auto& state = *m_state;
        if (!state.surface)
            throw std::runtime_error("Video presentation requires an on-screen surface");
        if (!width || !height)
            return false;
        if (!image.width || !image.height || image.width > 8192 || image.height > 8192
            || image.rgba.size() != size_t(image.width) * image.height * 4)
            throw std::invalid_argument("Invalid RGBA video frame");

        state.wait_frame();
        if (state.extent != vk::Extent2D(width, height) || state.recreate_surface)
            state.resize({width, height});

        const vk::Extent2D video_extent(image.width, image.height);
        if (state.video_extent != video_extent)
        {
            auto video = state.attachment(video_extent, color_format,
                vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst
                    | vk::ImageUsageFlagBits::eSampled,
                vk::ImageAspectFlagBits::eColor);
            auto staging = state.host_buffer(image.rgba.size(), vk::BufferUsageFlagBits::eTransferSrc);
            std::swap(video, state.video_image);
            std::swap(staging, state.image_buffer);
            state.video_extent = video_extent;
        }

        const auto acquired = state.acquire();
        if (!acquired)
            return false;

        auto* mapped = state.device->mapMemory(*state.image_buffer.memory, 0, image.rgba.size());
        std::memcpy(mapped, image.rgba.data(), image.rgba.size());
        state.device->unmapMemory(*state.image_buffer.memory);

        auto command = *state.commands;
        command.reset();
        command.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        auto frame = *state.video_image.image;
        transition(command, frame, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eUndefined,
            vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits::eTopOfPipe,
            vk::PipelineStageFlagBits::eTransfer, {}, vk::AccessFlagBits::eTransferWrite);
        const vk::BufferImageCopy copy(0, 0, 0, {vk::ImageAspectFlagBits::eColor, 0, 0, 1}, {},
            {image.width, image.height, 1});
        command.copyBufferToImage(*state.image_buffer.resource, frame, vk::ImageLayout::eTransferDstOptimal, copy);
        transition(command, frame, vk::ImageAspectFlagBits::eColor, vk::ImageLayout::eTransferDstOptimal,
            vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits::eTransfer,
            vk::PipelineStageFlagBits::eTransfer, vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eTransferRead);
        state.copy_to_swap(frame, video_extent, *acquired);
        command.end();
        state.submit(command, *acquired);
        return true;
    }

}
