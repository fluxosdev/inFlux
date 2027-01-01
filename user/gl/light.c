#include "internal.h"

/* What happens to every single vertex: matrices, light and fog. */

void gl_init_lights(void)
{
    static const float black[4] = { 0, 0, 0, 1 }, white[4] = { 1, 1, 1, 1 };
    for (int i = 0; i < MAX_LIGHTS; i++) {
        struct light *light = &gl.lights[i];
        *light = (struct light){
            .position = { 0, 0, 1, 0 },
            .direction = { 0, 0, -1 },
            .cutoff = 180,
            .attenuation = { 1, 0, 0 },
        };
        memcpy(light->ambient, black, sizeof(black));
        memcpy(light->diffuse, i == 0 ? white : black, sizeof(white));
        memcpy(light->specular, i == 0 ? white : black, sizeof(white));
    }
    for (int i = 0; i < 2; i++)
        gl.materials[i] = (struct material){
            .ambient = { 0.2f, 0.2f, 0.2f, 1 },
            .diffuse = { 0.8f, 0.8f, 0.8f, 1 },
            .specular = { 0, 0, 0, 1 },
            .emission = { 0, 0, 0, 1 },
        };
    for (int i = 0; i < 4; i++)
        gl.light_model_ambient[i] = i < 3 ? 0.2f : 1;
    gl.color_material_face = GL_FRONT_AND_BACK;
    gl.color_material_mode = GL_AMBIENT_AND_DIFFUSE;
    gl.shade_model = GL_SMOOTH;
}

static inline float limit(float value)
{
    return value > 1 ? 1 : value > 0 ? value : 0;
}

static inline void normalize(float v[3])
{
    float length = sqrtf(dot(v, v));
    if (length > 0) {
        v[0] /= length;
        v[1] /= length;
        v[2] /= length;
    }
}

/* --- Light ----------------------------------------------------------------- */

/* x to the power of y for 0 < x <= 1, as pow() would take longer than everything else here. A common
 * exponent such as 32 only needs some multiplications. */
static float raise(float x, float y)
{
    if (y != (float)(int)y)
        return powf(x, y);
    float result = 1;
    for (int left = (int)y; left > 0; left >>= 1) {
        if (left & 1)
            result *= x;
        x *= x;
    }
    return result;
}

/* Add what one light does to one side of a surface. `eye` is where the vertex is as seen by the
 * viewer. */
static void add_light(const struct light *light, const struct material *material,
                      const float eye[3], const float normal[3], float sum[3])
{
    float towards[3] = { light->position[0], light->position[1], light->position[2] };
    float strength = 1;
    if (light->position[3] != 0) {
        for (int i = 0; i < 3; i++)
            towards[i] = towards[i] / light->position[3] - eye[i];
        float distance = sqrtf(dot(towards, towards));
        float divisor = light->attenuation[0] + light->attenuation[1] * distance +
                        light->attenuation[2] * distance * distance;
        if (divisor > 0)
            strength = 1 / divisor;
        for (int i = 0; i < 3 && distance > 0; i++)
            towards[i] /= distance;
        if (light->cutoff != 180) {
            float direction[3] = { light->direction[0], light->direction[1], light->direction[2] };
            normalize(direction);
            float cosine = -dot(towards, direction);
            if (cosine <= 0 || cosine < cosf(light->cutoff * (float)(M_PI / 180)))
                return;
            strength *= raise(cosine, light->exponent);
        }
    } else {
        normalize(towards);
    }

    float diffuse = dot(normal, towards), specular = 0;
    if (diffuse > 0) {
        /* The brightest spot is where the normal is exactly between the light and the viewer. */
        float half[3] = { towards[0], towards[1], towards[2] };
        if (gl.is_viewer_local) {
            float viewer[3] = { -eye[0], -eye[1], -eye[2] };
            normalize(viewer);
            for (int i = 0; i < 3; i++)
                half[i] += viewer[i];
        } else {
            half[2] += 1;
        }
        normalize(half);
        float cosine = dot(normal, half);
        if (cosine > 0)
            specular = raise(cosine, material->shininess);
    } else {
        diffuse = 0;
    }
    for (int i = 0; i < 3; i++)
        sum[i] += strength * (light->ambient[i] * material->ambient[i] +
                              diffuse * light->diffuse[i] * material->diffuse[i] +
                              specular * light->specular[i] * material->specular[i]);
}

static void light_side(const struct material *material, const float eye[3], const float normal[3],
                       float result[4])
{
    float sum[3];
    for (int i = 0; i < 3; i++)
        sum[i] = material->emission[i] + gl.light_model_ambient[i] * material->ambient[i];
    for (int i = 0; i < MAX_LIGHTS; i++)
        if (gl.lights[i].enabled)
            add_light(&gl.lights[i], material, eye, normal, sum);
    for (int i = 0; i < 3; i++)
        result[i] = limit(sum[i]);
    result[3] = limit(material->diffuse[3]);
}

/* --- Fog ------------------------------------------------------------------- */

static float find_fog(const float eye[4])
{
    float distance = fabsf(eye[2]);
    float result;
    if (gl.fog_mode == GL_LINEAR) {
        result = gl.fog_end != gl.fog_start
               ? (gl.fog_end - distance) / (gl.fog_end - gl.fog_start) : distance < gl.fog_end;
    } else {
        float depth = gl.fog_density * distance;
        result = expf(gl.fog_mode == GL_EXP2 ? -depth * depth : -depth);
    }
    return limit(result);
}

/* --- Vertices -------------------------------------------------------------- */

void gl_process_vertex(const struct attributes *input, struct vertex *output)
{
    gl_update_matrices();
    transform(gl.combined, input->position, output->position);
    output->edge = input->edge;
    if (gl.has_texture_matrix) {
        float result[4];
        transform(gl.texture_matrix.matrices[gl.texture_matrix.top], input->texture, result);
        output->texture[0] = result[0];
        output->texture[1] = result[1];
        output->texture[2] = result[3];
    } else {
        output->texture[0] = input->texture[0];
        output->texture[1] = input->texture[1];
        output->texture[2] = input->texture[3];
    }

    float eye[4];
    if (gl.lighting || gl.fog)
        transform(gl.modelview.matrices[gl.modelview.top], input->position, eye);
    output->fog = gl.fog ? find_fog(eye) : 1;
    if (!gl.lighting) {
        for (int i = 0; i < 4; i++)
            output->colours[0][i] = limit(input->colour[i]);
        memcpy(output->colours[1], output->colours[0], sizeof(output->colours[0]));
        return;
    }

    if (eye[3] != 0 && eye[3] != 1)
        for (int i = 0; i < 3; i++)
            eye[i] /= eye[3];
    float normal[3];
    for (int i = 0; i < 3; i++)
        normal[i] = gl.normal_matrix[i] * input->normal[0] +
                    gl.normal_matrix[3 + i] * input->normal[1] +
                    gl.normal_matrix[6 + i] * input->normal[2];
    if (gl.normalize)
        normalize(normal);
    light_side(&gl.materials[0], eye, normal, output->colours[0]);
    if (gl.is_two_sided) {
        for (int i = 0; i < 3; i++)
            normal[i] = -normal[i];
        light_side(&gl.materials[1], eye, normal, output->colours[1]);
    } else {
        memcpy(output->colours[1], output->colours[0], sizeof(output->colours[0]));
    }
}

/* --- Functions ------------------------------------------------------------- */

/* Integers for colours use all of their range. */
static float colour_from(GLint value)
{
    return (float)((2.0 * value + 1) / 4294967295.0);
}

/* How many values the parameters of lights and materials have, or 0 for unknown ones. */
static int count_values(GLenum name)
{
    switch (name) {
    case GL_AMBIENT:
    case GL_DIFFUSE:
    case GL_SPECULAR:
    case GL_POSITION:
    case GL_EMISSION:
    case GL_AMBIENT_AND_DIFFUSE:
    case GL_LIGHT_MODEL_AMBIENT: return 4;
    case GL_SPOT_DIRECTION: return 3;
    case GL_SPOT_EXPONENT:
    case GL_SPOT_CUTOFF:
    case GL_CONSTANT_ATTENUATION:
    case GL_LINEAR_ATTENUATION:
    case GL_QUADRATIC_ATTENUATION:
    case GL_SHININESS:
    case GL_LIGHT_MODEL_LOCAL_VIEWER:
    case GL_LIGHT_MODEL_TWO_SIDE: return 1;
    default: return 0;
    }
}

/* Copy as many values as there are. The rest is 0. */
static void copy_values(GLenum name, const float *values, float result[4])
{
    int count = count_values(name);
    for (int i = 0; i < 4; i++)
        result[i] = i < count ? values[i] : 0;
}

static void convert_values(GLenum name, const GLint *values, float result[4])
{
    int count = count_values(name);
    for (int i = 0; i < 4; i++)
        result[i] = i >= count ? 0
                  : count == 4 && name != GL_POSITION ? colour_from(values[i]) : (float)values[i];
}

void glLightfv(GLenum number, GLenum name, const GLfloat *source)
{
    float values[4];
    copy_values(name, source, values);
    if (RECORD(OP_LIGHT, I(number), I(name), F(values[0]), F(values[1]), F(values[2]), F(values[3])))
        return;
    REQUIRE_OUTSIDE();
    if (number < GL_LIGHT0 || number >= GL_LIGHT0 + MAX_LIGHTS) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    struct light *light = &gl.lights[number - GL_LIGHT0];
    const float *modelview = gl.modelview.matrices[gl.modelview.top];
    switch (name) {
    case GL_AMBIENT: memcpy(light->ambient, values, sizeof(values)); break;
    case GL_DIFFUSE: memcpy(light->diffuse, values, sizeof(values)); break;
    case GL_SPECULAR: memcpy(light->specular, values, sizeof(values)); break;
    case GL_POSITION: transform(modelview, values, light->position); break;
    case GL_SPOT_DIRECTION: {
        float result[4];
        values[3] = 0;
        transform(modelview, values, result);
        memcpy(light->direction, result, sizeof(light->direction));
        break;
    }
    case GL_SPOT_EXPONENT:
        if (values[0] < 0 || values[0] > 128)
            gl_fail(GL_INVALID_VALUE);
        else
            light->exponent = values[0];
        break;
    case GL_SPOT_CUTOFF:
        if (values[0] < 0 || (values[0] > 90 && values[0] != 180))
            gl_fail(GL_INVALID_VALUE);
        else
            light->cutoff = values[0];
        break;
    case GL_CONSTANT_ATTENUATION:
    case GL_LINEAR_ATTENUATION:
    case GL_QUADRATIC_ATTENUATION:
        if (values[0] < 0)
            gl_fail(GL_INVALID_VALUE);
        else
            light->attenuation[name - GL_CONSTANT_ATTENUATION] = values[0];
        break;
    default: gl_fail(GL_INVALID_ENUM);
    }
}

void glLightiv(GLenum light, GLenum name, const GLint *values)
{
    float converted[4];
    convert_values(name, values, converted);
    glLightfv(light, name, converted);
}

/* The functions for a single value are not for those with several. */
static bool is_single(GLenum name)
{
    if (count_values(name) == 1)
        return true;
    gl_fail(GL_INVALID_ENUM);
    return false;
}

void glLightf(GLenum light, GLenum name, GLfloat value)
{
    if (is_single(name))
        glLightfv(light, name, &value);
}

void glLighti(GLenum light, GLenum name, GLint value)
{
    glLightf(light, name, (float)value);
}

void glLightModelfv(GLenum name, const GLfloat *source)
{
    float values[4];
    copy_values(name, source, values);
    if (RECORD(OP_LIGHT_MODEL, I(name), F(values[0]), F(values[1]), F(values[2]), F(values[3])))
        return;
    REQUIRE_OUTSIDE();
    switch (name) {
    case GL_LIGHT_MODEL_AMBIENT: memcpy(gl.light_model_ambient, values, sizeof(values)); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: gl.is_viewer_local = values[0] != 0; break;
    case GL_LIGHT_MODEL_TWO_SIDE: gl.is_two_sided = values[0] != 0; break;
    default: gl_fail(GL_INVALID_ENUM);
    }
}

void glLightModeliv(GLenum name, const GLint *values)
{
    float converted[4];
    convert_values(name, values, converted);
    glLightModelfv(name, converted);
}

void glLightModelf(GLenum name, GLfloat value)
{
    if (is_single(name))
        glLightModelfv(name, &value);
}

void glLightModeli(GLenum name, GLint value)
{
    glLightModelf(name, (float)value);
}

static bool set_material(GLenum face, GLenum name, const float values[4])
{
    if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK)
        return false;
    for (int i = 0; i < 2; i++) {
        if (face == (i == 0 ? GL_BACK : GL_FRONT))
            continue;
        struct material *material = &gl.materials[i];
        switch (name) {
        case GL_AMBIENT: memcpy(material->ambient, values, sizeof(material->ambient)); break;
        case GL_DIFFUSE: memcpy(material->diffuse, values, sizeof(material->diffuse)); break;
        case GL_AMBIENT_AND_DIFFUSE:
            memcpy(material->ambient, values, sizeof(material->ambient));
            memcpy(material->diffuse, values, sizeof(material->diffuse));
            break;
        case GL_SPECULAR: memcpy(material->specular, values, sizeof(material->specular)); break;
        case GL_EMISSION: memcpy(material->emission, values, sizeof(material->emission)); break;
        case GL_SHININESS: material->shininess = values[0]; break;
        default: return false;
        }
    }
    return true;
}

/* This is one of the few functions that can be used between glBegin and glEnd. */
void glMaterialfv(GLenum face, GLenum name, const GLfloat *source)
{
    float values[4];
    copy_values(name, source, values);
    if (RECORD(OP_MATERIAL, I(face), I(name), F(values[0]), F(values[1]), F(values[2]),
               F(values[3])))
        return;
    if (name == GL_SHININESS && !(values[0] >= 0 && values[0] <= 128))
        gl_fail(GL_INVALID_VALUE);
    else if (!set_material(face, name, values))
        gl_fail(GL_INVALID_ENUM);
    else
        gl_track_colour();
}

void glMaterialiv(GLenum face, GLenum name, const GLint *values)
{
    float converted[4];
    convert_values(name, values, converted);
    glMaterialfv(face, name, converted);
}

void glMaterialf(GLenum face, GLenum name, GLfloat value)
{
    if (is_single(name))
        glMaterialfv(face, name, &value);
}

void glMateriali(GLenum face, GLenum name, GLint value)
{
    glMaterialf(face, name, (float)value);
}

void gl_track_colour(void)
{
    if (gl.color_material)
        set_material(gl.color_material_face, gl.color_material_mode, gl.current.colour);
}

void glColorMaterial(GLenum face, GLenum mode)
{
    if (RECORD(OP_COLOR_MATERIAL, I(face), I(mode)))
        return;
    REQUIRE_OUTSIDE();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_AMBIENT && mode != GL_DIFFUSE && mode != GL_AMBIENT_AND_DIFFUSE &&
         mode != GL_SPECULAR && mode != GL_EMISSION)) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    gl.color_material_face = face;
    gl.color_material_mode = mode;
    gl_track_colour();
}

void glShadeModel(GLenum mode)
{
    if (RECORD(OP_SHADE_MODEL, I(mode)))
        return;
    REQUIRE_OUTSIDE();
    if (mode != GL_FLAT && mode != GL_SMOOTH)
        gl_fail(GL_INVALID_ENUM);
    else
        gl.shade_model = mode;
}

void glGetLightfv(GLenum number, GLenum name, GLfloat *values)
{
    REQUIRE_OUTSIDE();
    if (number < GL_LIGHT0 || number >= GL_LIGHT0 + MAX_LIGHTS) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    const struct light *light = &gl.lights[number - GL_LIGHT0];
    switch (name) {
    case GL_AMBIENT: memcpy(values, light->ambient, sizeof(light->ambient)); break;
    case GL_DIFFUSE: memcpy(values, light->diffuse, sizeof(light->diffuse)); break;
    case GL_SPECULAR: memcpy(values, light->specular, sizeof(light->specular)); break;
    case GL_POSITION: memcpy(values, light->position, sizeof(light->position)); break;
    case GL_SPOT_DIRECTION: memcpy(values, light->direction, sizeof(light->direction)); break;
    case GL_SPOT_EXPONENT: *values = light->exponent; break;
    case GL_SPOT_CUTOFF: *values = light->cutoff; break;
    case GL_CONSTANT_ATTENUATION:
    case GL_LINEAR_ATTENUATION:
    case GL_QUADRATIC_ATTENUATION:
        *values = light->attenuation[name - GL_CONSTANT_ATTENUATION];
        break;
    default: gl_fail(GL_INVALID_ENUM);
    }
}

void glGetMaterialfv(GLenum face, GLenum name, GLfloat *values)
{
    REQUIRE_OUTSIDE();
    if (face != GL_FRONT && face != GL_BACK) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    const struct material *material = &gl.materials[face == GL_BACK];
    switch (name) {
    case GL_AMBIENT: memcpy(values, material->ambient, sizeof(material->ambient)); break;
    case GL_DIFFUSE: memcpy(values, material->diffuse, sizeof(material->diffuse)); break;
    case GL_SPECULAR: memcpy(values, material->specular, sizeof(material->specular)); break;
    case GL_EMISSION: memcpy(values, material->emission, sizeof(material->emission)); break;
    case GL_SHININESS: *values = material->shininess; break;
    default: gl_fail(GL_INVALID_ENUM);
    }
}
