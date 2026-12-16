#pragma once
// 최소 COM 스마트 포인터. 복사는 막고 이동만 허용한다.
// 사용 예: ComPtr<IMMDevice> dev; enumerator->GetDevice(id, dev.put());
//          CoCreateInstance(..., reinterpret_cast<void**>(ptr.put()));

namespace sm {

template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    ComPtr(ComPtr&& other) noexcept : p_(other.p_) { other.p_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            p_ = other.p_;
            other.p_ = nullptr;
        }
        return *this;
    }

    T* get() const { return p_; }
    // 기존 포인터를 Release한 뒤 받을 주소를 준다
    T** put() {
        reset();
        return &p_;
    }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }

    void reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }
    // 참조를 넘겨받는다 (AddRef 하지 않음)
    void attach(T* p) {
        reset();
        p_ = p;
    }
    // 소유권을 넘긴다 (Release 하지 않음)
    T* detach() {
        T* p = p_;
        p_ = nullptr;
        return p;
    }

private:
    T* p_ = nullptr;
};

}  // namespace sm
