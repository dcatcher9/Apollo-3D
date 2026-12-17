<script setup>
import Checkbox from './Checkbox.vue'

const commands = defineModel({ type: Array, required: true })

function insert(index) {
  commands.value = commands.value.toSpliced(index, 0, {
    do: '',
    undo: '',
    elevated: false,
  })
}

function remove(index) {
  commands.value = commands.value.toSpliced(index, 1)
}
</script>

<template>
  <div v-if="commands.length" class="table-responsive">
    <table class="table align-middle">
      <thead>
        <tr>
          <th scope="col">
            <i class="fa-solid fa-play"></i> {{ $t('_common.do_cmd') }}
          </th>
          <th scope="col">
            <i class="fa-solid fa-undo"></i> {{ $t('_common.undo_cmd') }}
          </th>
          <th scope="col">
            <i class="fa-solid fa-shield-alt"></i> {{ $t('_common.run_as') }}
          </th>
          <th scope="col">
            <span class="visually-hidden">{{ $t('apps.actions') }}</span>
          </th>
        </tr>
      </thead>
      <tbody>
        <tr v-for="(command, i) in commands" :key="i">
          <td>
            <input
              v-model="command.do"
              type="text"
              class="form-control monospace"
              :aria-label="$t('_common.do_cmd')"
            />
          </td>
          <td>
            <input
              v-model="command.undo"
              type="text"
              class="form-control monospace"
              :aria-label="$t('_common.undo_cmd')"
            />
          </td>
          <td>
            <Checkbox
              :id="'prep-cmd-admin-' + i"
              v-model="command.elevated"
              label="_common.elevated"
              desc=""
            />
          </td>
          <td>
            <div class="d-flex gap-2 justify-content-end">
              <button
                type="button"
                class="btn btn-outline-danger"
                :aria-label="$t('apps.delete')"
                @click="remove(i)"
              >
                <i class="fa-solid fa-trash"></i>
              </button>
              <button
                type="button"
                class="btn btn-outline-success"
                :aria-label="$t('config.add')"
                @click="insert(i)"
              >
                <i class="fa-solid fa-plus"></i>
              </button>
            </div>
          </td>
        </tr>
      </tbody>
    </table>
  </div>
  <button
    type="button"
    class="btn btn-outline-success align-self-start"
    @click="insert(commands.length)"
  >
    <i class="fa-solid fa-plus me-1"></i>{{ $t('apps.add_cmds') }}
  </button>
</template>
